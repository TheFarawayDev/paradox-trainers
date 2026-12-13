# Paradox feature expansion: implementation spec

Target: Supreme Ruler 2030 12.1.1376 (folder v1348, PE timestamp 0x6B09C8BC, image base 0x140000000).
All addresses below are RVAs. Each one was verified by static disassembly in the RE passes (`.research/*_verify/`).
Each address a coding agent needs has a signature in `docs/sigs_features.ini`. That file holds **176 new entries**. Every one
matches exactly once and resolves to its v1348 value, checked with `verify_sigs.py` against a merged copy of
`data/sigs.ini` and the new file (result: 314 OK, plus the 2 existing MANUAL literals). All new entries are `required = 0`.
Code must look up addresses **by signature name** through `sigs::Get` / `sigs::Ok`. Never hard-code an RVA. A feature whose
signatures do not resolve must grey itself out.

Confidence tags: **[H]** high, **[M]** medium, **[L]** low (listed in section 6 and not to be built yet).

---------------------------------------------------------------------------------------------------------------------

## 0. How long until it's done (estimate)

| Work package (section 7) | Size | Notes |
|---|---|---|
| WP0 Foundation (ids, permission model, ModState, hook framework, page stubs, sig merge) | 1 - 1.5 days | Must land first. Everything else depends on it |
| WP1 Cheats page + global cheat bits + MP hygiene | 1 day | |
| WP2 Countries + Government | 1.5 - 2 days | |
| WP3 Diplomacy | 1 - 1.5 days | |
| WP4 Military (unit modifiers, batch ops, category sorting) | 2 days | Most hooks |
| WP5 Map (terrain, resources, pop, loyalty, roads/rails, facilities) | 1.5 days | |
| WP6 Technology | 0.5 - 1 day | |
| WP7 Multiplayer / Fields / Overview UI | 1 day | |
| Two-PC MP desync test pass + fixes | 1 - 2 days | Needs two real machines or two Steam accounts |

With WP1-WP7 run in parallel after WP0, the elapsed time is about **4-6 working days**, plus the MP test pass. Features
tagged [M] still need a runtime check in game. Budget about half a day of fixes per area for them.

---------------------------------------------------------------------------------------------------------------------

## 1. Cross-cutting framework (WP0, implement first)

### 1.1 Determinism rules (apply to every command and every hook)

1. Game state changes happen **only** in a sync command's `apply` (sim thread, sim lock held, every PC, same slice). The
   other place is the ModState enforcement code (1.4), which runs from sim-thread hooks on every PC.
2. Payloads address regions by **CVP id** (`RegionCvpId`), units by **unit id** (+0x18), and hexes by **(x,y) on the primary map**.
   Never use pointers. Runtime region indices appear only after `RegionFromCvp` in apply.
3. Never read local-only state in apply or enforcement. This includes `player_region_index` 0x18494E0, `acting_region_ptr`,
   `hover_hex`, `selected_units`, UI mode beyond "in game", the pending policy block (region+0xF0..+0xA5F0), region+0x1D0/+0x1D4,
   and region+0x1BAFC.
4. Native apply functions take `dl = pass`. **Always call with dl = 1 (apply/commit) only.** Never use dl = 0 from a handler,
   because that runs the local preview and can submit native commands. The one exception is ResearchCancel, which the game's
   own event code calls with 0 and then 1.
5. Never draw from the global UI/AI RNG `global_rng_state` (0xE9ADA8). It is also drawn by UI code. For random effects
   inside a handler, use a Paradox hash: `Mix64(cmd.seq, slice, unitId) % 10000 < p`. Do **not** consume the sim RNG
   (`sim_rng_state`) either, because that would shift the game's own RNG stream relative to vanilla. Both would be
   deterministic, but the hash leaves the game untouched.
6. New unit and facility ids are made inside the handler: `id = (++*(u32*)unit_id_counter) | 0x80000000`. This is the game's
   precedent (func_8167F9 and the event at 74BB54). Never pick an id on the submitting PC.
7. Bulk loops are bounded. Anything over about 2,000 game calls (world peace, mass war) uses a **cursor stored in ModState**
   that advances a fixed number of steps per slice in the slice callback. This is identical on every PC.
8. Every hook detour checks `game::detail::OnSimThread()`. If it is false, the detour passes straight through to the
   original. It also passes through while `InLoadGame()` (1.5) is true, except the LoadGame hook itself.
9. Bitsets are lazily allocated `u64[16]` blocks. When one must be created, call `game_new(0x80)` (C2F760, a zeroing
   calloc), as the game does. A NULL bitset hashes the same as an all-zero one.

### 1.2 Command id scheme (edits.h)

Keep the existing ids and continue the area grouping (`0xAAnn`, AA = area). 0xFFF0-0xFFFF are reserved by the sync engine.

| Id | Name | Area | Rule | Section |
|---|---|---|---|---|
| 0x0101 | kSetField (existing) | Countries | O | |
| 0x0102 | kSetProduct (existing) | Countries | O | |
| 0x0103 | kSetRelation (existing) | Diplomacy | O(A) | |
| **0x0104** | kAddTreasury | Countries | O | 2.2 |
| **0x0105** | kAddProducts | Countries | O | 2.2 |
| **0x0106** | kRevealRegions | Countries | O | 2.2 |
| 0x0201 | kAnnex (existing) | Countries | H | |
| 0x0202 | kLiberate (existing) | Countries | H | |
| 0x0203 | kColonize (existing) | Countries | H | |
| 0x0204 | kPaintHexes (existing) | Map | H | |
| **0x0205** | kPaintTerrain | Map | H | 2.6 |
| **0x0206** | kSetHexResource | Map | H | 2.6 |
| **0x0207** | kSetHexPopulation | Map | H | 2.6 |
| **0x0208** | kSetHexLoyalty | Map | H | 2.6 |
| **0x0209** | kTransport | Map | O(owned hexes) / H | 2.6 |
| **0x020A** | kRevolt | Countries | H | 2.2 |
| **0x020B** | kBuildFacility | Map | O(owned hex) / H | 2.6 |
| 0x0301 | kSpawnUnits (existing) | Military | O | |
| 0x0302 | kUnitField (existing) | Military | O(unit owner) | |
| 0x0303 | kRefillUnits (existing) | Military | O | |
| **0x0304** | kSpawnUnitsEx | Military | O | 2.5 |
| **0x0305** | kUnitsChangeOwner | Military | H | 2.5 |
| **0x0306** | kUnitsSetField | Military | O(unit owner) | 2.5 |
| **0x0307** | kUnitsDestroy | Military | O(unit owner) / H | 2.5 |
| **0x0308** | kUnitsTeleport [M] | Military | O(unit owner) | 2.5 |
| **0x0309** | (reserved) | | | |
| **0x030A** | kDecimate | Military | H | 2.5 |
| **0x030B** | kSpawnBestUnits | Military | O | 2.5 |
| 0x0401 | kCompleteTech (existing) | Tech | O | |
| 0x0402 | kAllTech (existing) | Tech | O | |
| **0x0403** | kGrantTech | Tech | O | 2.7 |
| **0x0404** | kRevokeTech | Tech | O / H | 2.7 |
| **0x0405** | kGrantTechLevel | Tech | O | 2.7 |
| **0x0406** | kUnlockDesign | Tech | O | 2.7 |
| **0x0407** | kLockDesign | Tech | O / H | 2.7 |
| **0x0408** | kCopyKnown | Tech | O(dst) | 2.7 |
| **0x0409** | kSetResearchLock | Tech | H | 2.7 |
| **0x0501** | kSetTreaty | Diplomacy | O(A) | 2.3 |
| **0x0502** | kDeclareWar | Diplomacy | O(A) | 2.3 |
| **0x0503** | kMakePeace | Diplomacy | O(A) | 2.3 |
| **0x0504** | kWorldPeace | Diplomacy | H | 2.3 |
| **0x0505** | kCancelTreaty | Diplomacy | O(A) | 2.3 |
| **0x0506** | kSetSanction | Diplomacy | O(A) | 2.3 |
| **0x0507** | kWorldMarketMember | Diplomacy | O | 2.3 |
| **0x0508** | kSetIntegrity | Diplomacy | O | 2.3 |
| **0x0509** | kAdjustWarJustification | Diplomacy | O(owner) | 2.3 |
| **0x050A** | kSetWarProtection | Diplomacy | H | 2.3 |
| **0x050B** | kSetRelationLock | Diplomacy | H | 2.3 |
| **0x050C** | kMassWar | Diplomacy | H | 2.3 |
| **0x0601** | kReshuffleCabinet | Government | O | 2.4 |
| **0x0602** | kAppointMinister | Government | O | 2.4 |
| **0x0603** | kSetLeader | Government | O | 2.4 |
| **0x0604** | kChangeGovernment | Government | O | 2.4 |
| **0x0605** | kKillLeader | Government | H | 2.4 |
| **0x0606** | kSetAiStance | Government | O | 2.4 |
| **0x0607** | kSetDefcon | Government | O | 2.4 |
| **0x0608** | kSetAiInitiative | Government | O | 2.4 |
| **0x0609** | kSetConquestChoice | Government | O | 2.4 |
| **0x060A** | kRegionDecision | Government | O | 2.4 |
| **0x060B** | kRenameRegion | Government | O | 2.4 |
| **0x060C** | kSetFlag | Government | O | 2.4 |
| **0x060D** | kSetColor | Government | O | 2.4 |
| **0x0701** | kSetCheatBits | Cheats | H | 2.1 |
| **0x0702** | kPutin [M] | Cheats | H | 2.1 |
| **0x0703** | kDemocracy | Cheats | H (all) / O (own) | 2.1 |
| **0x0801** | kSetRegionMods | Modifiers | O (own) / H | 1.4 |
| **0x0802** | kSetRegionModValue | Modifiers | O (own) / H | 1.4 |
| **0x0803** | kSetMinHexSupply | Modifiers | H | 1.4 |
| **0x0804** | kModStateSnapshot | Modifiers | H only | 1.4 |
| **0x0901** | kSetPolicy | Multiplayer | H only | 1.3 |

Rules: **H** = host only in MP. **O** = any player for their own country; the host may do it for any country. **O(A)** = own
country must be the acting side A. **L** = local and not synced. In single player, everything is allowed.

### 1.3 Permission model (deterministic, apply side)

The existing check is submit-side only (`allowClientEdits` in `lsAllows`). Keep it as the master switch. Then add an
**apply-side** check that every PC computes identically:

* `sync::Command` gains `uint16_t sourceRegion`. This is the runtime index from the game command header +0x10. hooks_game
  already reads it as `h->src`. Thread it through `OnLockstepCommand(data,len,slice,seq,src)`. In Solo it is 0.
* `edits::detail::Permit(const sync::Command& c, Rule rule, Category cat, int targetRegion, std::string& err)`:
  1. Not MP: allow.
  2. `c.origin == game::HostSteamId()` (session +0x2E8; every PC has the same value): allow.
  3. `rule == H`: refuse, with "host only".
  4. `(policy.clientCategories & cat) == 0`: refuse.
  5. `rule == O` and `targetRegion != c.sourceRegion` and `!policy.clientsAnyCountry`: refuse.
  A refusal is a normal apply failure: every PC logs the same error and nothing changes.
* The UI must call the same rule locally to grey out controls. The tooltip reads "Host only in multiplayer" or "Only for your
  own country".
* **Policy** is part of ModState (1.4) and is changed by `kSetPolicy 0x0901` `{u32 clientCategories, u8 flags}`. The apply side
  accepts it only from the host. Flag bits: 1 = clientsAnyCountry, 2 = allowMapReveal (fullmapshow), 4 = allowLocalCheats.
  Defaults: all categories except Cheats and Modifiers (global); clientsAnyCountry = 0; allowMapReveal = 1.
* Categories (bits): 1 Countries, 2 Government, 4 Diplomacy, 8 Military, 0x10 Map, 0x20 Technology, 0x40 Cheats/Global,
  0x80 Country modifiers.

### 1.4 ModState: persistent modifiers (new `src/game/mods.h/.cpp`)

ModState is a replicated, deterministic state struct. It changes **only** inside lockstep command applies and is enforced
from sim-thread hooks on every PC.

```
struct RegionMods {              // keyed by CVP id, kept in a std::map<uint16_t,...> (sorted -> deterministic iteration)
  uint32_t flags;                // bits below
  double   treasuryFloor;        // kModTreasuryFloor
  float    civApproval, milApproval;   // kModFreezeApproval
  uint8_t  stance, agenda;       // kModLockStance (0xFF = don't touch)
  uint8_t  initiative[4];        // kModLockInitiative (0xFF = don't touch)
  uint8_t  conquestChoice;       // kModAiColonize (0 annex,1 colonize,2 liberate)
};
flags: 0 Invincible | 1 NoResupply | 2 FastMove | 3 OneDayBuild | 4 BuildAnyDesign | 5 MaxStats | 6 AutoReinforce
       7 InstantConstruction [M, experimental] | 8 TreasuryFloor | 9 FreezeApproval | 10 LockStance | 11 LockInitiative
       12 AiColonize | 13 WarProtected
struct GlobalMods {
  uint32_t ownedMask[5], value[5];   // cheat words: 0 F3AF80 cheat_flags, 1 F3AF84 cheat_flags2, 2 F3AF88 cheat_dip_flags,
                                     //              3 22D79F0 game_flags2, 4 22D79F4 game_flags3
  uint8_t  minHexSupply;             // 0 = off
  Policy   policy;                   // 1.3
  struct { bool active; uint16_t exceptCvp, i, j; } worldPeace;
  struct { bool active; uint16_t targetCvp; uint8_t mode; uint16_t i; } massWar;
};
lists (sorted vectors): warProtectPairs {a,b}, relationLocks {a,b,kind,value}, researchLocks {cvp,kind,id}
```

Commands (owned by WP0, in mods.cpp):

| Cmd | Payload | Apply |
|---|---|---|
| kSetRegionMods 0x0801 | `u16 cvp (0 = every active region; H only), u32 set, u32 clear` | `flags = (flags & ~clear) | set`. Remove the entry when flags==0. Reject unknown bits. Bit 7 needs the host |
| kSetRegionModValue 0x0802 | `u16 cvp, u8 which, f64 value` | which: 0 treasuryFloor (0..1e15), 1 civApproval (0..1), 2 milApproval (0..1), 3 stance (0..4), 4 agenda (0..9), 5 initiative all 4 (0..100), 6..9 initiative[i], 10 conquestChoice (0..2). Validate the range and NaN |
| kSetMinHexSupply 0x0803 | `u8 level` | `global.minHexSupply = level` |
| kModStateSnapshot 0x0804 | `u32 version=1, blob` (the whole ModState, sorted) | Host only. Replaces the entire state on every PC. Sent automatically by the host: (a) at the first slice after a game start or load (hooks_game's dl=1 StartGame path at 727F15), (b) when the Paradox roster gains a peer, (c) from a Multiplayer page button. The host requests a lockstepped pause (`RequestSpeed(0)`) when a peer joins and resumes once the snapshot has applied. That closes the window where the joiner still has the default state |

**Enforcement hooks** (WP0 provides the dispatch; each area agent registers its own enforcer):

```
namespace sc::mods {
  using SliceEnforcer = void(*)(uint32_t slice);   // sim thread, every PC, after the game's slice events
  using DayEnforcer   = void(*)(int32_t day);
  void AddSliceEnforcer(SliceEnforcer); void AddDayEnforcer(DayEnforcer);   // registration order = call order (fixed at init)
  const ModState& State();   // read-only for enforcers and hooks (sim thread)
}
```
The slice dispatcher is called from the existing `SetSliceCallback`, which is the `slice_events` 792450 hook. It runs on the
dl==0 path only (78B8A7); the dl==1 call is StartGame 727F15. Enforcers run in this fixed order:
1. Cheat words (WP1, 2.1).
2. World-peace / mass-war cursors (WP3).
3. Every 15th slice: NoResupply refill (WP4).
4. Every 60th slice: min hex supply floor (WP5).
Day enforcers run from `SetDayCallback`.

**Watchdog**: mods.cpp registers HashSection **"Paradox state"**. Entry 0 = GlobalMods, entries 1..n = one per RegionMods,
plus the lists. It also registers **"Globals"**:
* entry 0: `*unit_id_counter` and `*unit_list_count`
* entry 1: each cheat word masked with `ownedMask`
* entry 2: `cheats_allowed_flags` dword
The SpawnUnits RE found that F3AF80 & 0x426 and 22D79EC feed sim maths, so those must match across PCs.

**Persistence**: ModState is not in the savegame. It is cleared on "new scenario" and kept across loads within the session.
In MP the host's snapshot (above) is authoritative after every load. A sidecar file next to the save is optional and not in
this scope.

### 1.5 Hook framework (new `src/game/hooks_ext.h/.cpp`, WP0)

WP0 installs every new detour (MinHook, same in-flight counter and unload rules as hooks_game.cpp). Each detour forwards to a
handler slot that the area agent sets. If no handler is set, the detour calls the original. Every detour passes straight
through when `!OnSimThread()` or when sigs are missing.

| Hook | Sig | Signature (x64) | Handler set by | Purpose |
|---|---|---|---|---|
| LoadGame | `load_game` | `?(rcx world, dl, r8b)` 0xBE9260 | WP0 itself | `++g_inLoad` on entry, `--` on exit. Exposes `InLoadGame()`. After exit, the next slice is "post-load" |
| CreateUnit | existing `create_unit` | `Unit* (rcx region, dl bNew, r8d id, r9d design, [20] f32 str, [28] u32 hex, [30] u32 flags)` 0x6ECC20 | WP4 | OneDayBuild post-hook |
| ApplyLosses | `unit_apply_losses` | Positional x64 prototype `float (uintptr_t target /*rcx*/, float losses /*xmm1*/, uint8_t flag /*r8b*/, float f4 /*xmm3*/, uint64_t a5 /*[rsp+20]*/, uintptr_t attacker /*[rsp+28]*/)` 0x7E3C50. edx is overwritten at 7E3C6B, so arg 2 is the float | WP4 | Invincible: return 0.0f without calling the original. The only external caller, Fire 7E14E7, ignores xmm0 |
| CanRegionBuildDesign | `can_build_design` | `bool (rcx Design*, edx, r8d, r9d regionIdx, [20] u8, [28] i32 arg6, [30] u8, [38] i32, [40] u8, [48] u8)` 0x7A1560. **r9d is the region index** (7A15B9 `cmove r14d,r9d`, then world+0x750D20+r14*8). rcx is the Design* | WP4 | BuildAnyDesign: when region r9d is flagged, call the original with r8d=0x100, r9d=-1, arg6=-1 (exactly what the allunit bit does at 7A157D..7A15B9). Forward all 10 args |
| DeclareWar | `declare_war` | `(rcx declarer, dl pass, r8d target, r9b directReverse, [20] u8 noPenalty)` 0x6F39A0 | WP3 | War protection: when blocked, return 0 and skip the original, in **both** passes. Before relying on that, verify the callers 4C5BAC, 6F1AE4, 700E50/E65, 704212/22B, 7475EE.. ignore rax [M] |
| CompleteResearch | `complete_research` | `(rcx region, rdx node)` 0x6E3210, sole caller 760C66 | WP6 | Research lock: when locked, set node+0x20 and node+0x24 `|= 0x80000000` and skip the original |
| 8 unit-AI fns | `unit_ai_land` .. `unit_ai2_other` | `void (rcx Unit*, edx elapsed)` | WP4 | FastMove and NoResupply wrappers |
| ComputeMovement | `unit_compute_movement` | `(rcx unit, edx hex, r8b, r9b, [28] ptr)` 0x7EA230 | WP4 | FastMove (5 args forwarded) |

Note on CanRegionBuildDesign: its callers include UI code (53A170). Off the sim thread the handler applies the same pure
ModState decision. It writes nothing, so the build menu also shows unlocked designs. Every other detour passes through off
the sim thread.

Optional, SP only: patch the capitulation site `capitulation_ai_annex_site` (764ECB). This is **not** in this scope; the MP
path already honours conquest choices (2.4 G10).

### 1.6 Shared helpers (WP0, `src/game/edits_detail.h`)

Move these out of the anonymous namespace in edits.cpp: `Printf`, `SetWhy`, `RegionOk`, `RegionFromCvp`, `GameReady`,
`ApplyReady`, `Need`, `Malformed`, `RegionLabel`, `DesignLabel`, `TechLabel`, `FormatMoney`.

Add:
* `Permit` (1.3)
* `HexRefFor(x,y,HexRef&)` (primary map `[world]`, x wrapped when map+0xD8&2, y range-checked; idx = y*W+x; cell = map[0]+idx*16; extra = map[8]+idx*8; units = map[0x10]+idx*8; packed = x | y<<16)
* `RegionPtrFromIdx`
* `FindUnit(id)` (existing `find_unit_by_id`)
* `NewUnitId()` (rule 1.1.6)
* `Mix64`
* `OnSimThread()` and `InLoadGame()` (from hooks)
* SEH-guarded call wrappers in the style of actions.cpp (`__try` around every game call; return false on a fault)

Also declare one registrar per area, each called from `edits::Register()`: `void RegisterCheatCommands()`,
`RegisterCountryCommands()`, `RegisterGovernmentCommands()`, `RegisterDiplomacyCommands()`, `RegisterUnitCommands()`,
`RegisterMapCommands()` and `RegisterTechCommands()`.

---------------------------------------------------------------------------------------------------------------------

## 2. Features by page

Payloads use wire::Writer raw mode, little endian. `hexes` = `u16 n (1..4096), n x (i16 x, i16 y)`. `ids` = `u16 n (1..512),
n x u32 unitId`. Every apply re-validates everything (lengths, ranges, CVPs, design/tech ranges, `Malformed`).

### 2.1 Cheats page (NEW, `page_game_cheats.cpp`)

Sidebar group "Game". The page has four cards: *Global cheat toggles*, *One-shot cheats*, *Local view*, *Single-player
console*. A status line shows "MP cheat hygiene: N bits enforced" and lists each owned bit with its value.

**X1 Global cheat toggles [H]**. Command `kSetCheatBits 0x0701` `{u8 word 0..4, u32 mask, u32 value}`.
Apply: refuse any bit outside the whitelist. `global.ownedMask[w] |= mask; value[w] = (value[w] & ~mask) | (value & mask)`.
Enforcer (slice, WP1): skip while `InLoadGame()`. Otherwise, for each word: `_InterlockedAnd(p, ~(owned & ~value));
_InterlockedOr(p, owned & value)`. Only bits are touched, because F3AF80 also holds UI option bits that the UI thread
writes with a non-atomic read-modify-write. The every-slice re-assert covers that race.

Whitelist and UI labels (toggle switches):

| Word | Bit | Label | Consumer (verified) | Note |
|---|---|---|---|---|
| 0 `cheat_flags` | 0x2 | Build any unit design (all countries) | 7A157D | per-country version: kModBuildAnyDesign |
| 0 | 0x4 | One-day construction (all) | CreateUnit 6ED0C4 | daysLeft = 1.5 |
| 0 | 0x8 | Freeze time (skip daily simulation) | 76DE37 | freezes everyone |
| 0 | 0x10 | Events fire immediately | 4B677A + ~20 sites | |
| 0 | 0x20 | Instant production completion | 7762C2 | |
| 0 | 0x40 | AI makes more offers | 4BC1FD | |
| 0 | 0x80 | AI units don't move | 9120AE, B87D24 | |
| 0 | 0x100 | Reveal hidden units ("q") | about 50 sim + UI sites | sim-affecting |
| 0 | 0x400 | Triple movement speed (all) | about 52 sites | per-country version: kModFastMove |
| 0 | 0x1000 | AI air requests (airequest) | single consumer | label "experimental" |
| 0 | 0x800 | launchattack | 961F0 clears it for the LOCAL player at 31A6CB | **refuse in MP**. SP only, as a local console toggle (X5) |
| 1 `cheat_flags2` | 0x40000000 | 007 (covert ops always succeed) [M label] | B44101 + 4 more | changes RNG draw count, so it must flip at the same slice (it does) |
| 1 | 0x400000 / 0x800000 | selloffunits / reviveall | single consumers | label "experimental" |
| 2 `cheat_dip_flags` | 0x400 | AI accepts diplomatic offers (partly) | 85000 (one treaty class), 8516C [M] | label says "some offer types" |
| 2 | 0x80 | Mutual defence auto-join | 4B8B30, 4B8E56 | |
| 3 `game_flags2` | 0x2000000 | Speed lock | 5327BC | |
| 4 `game_flags3` | 0x2 | Charge! (no readiness gate) | 7A5319 | |
| 4 | 0x4 | Magic resupply (GMC rule) | 10 readers, 866CA2.. | game rule, not owned by default |

**Default ownedMask** (MP hygiene; every bit defaults to 0, forced on every PC from the first post-load slice):
F3AF80 0x1FFE, F3AF84 0x40C00000, F3AF88 0x481, 22D79F0 0x2000000, 22D79F4 0x2.
In **SP** the default ownedMask is 0, so the game's own console keeps working, and bits are owned only once Paradox sets them.
The `load_game` first instruction clears F3AF80 & 0x1E. That is why enforcement waits for `!InLoadGame()`.

**X2 Treasury shortcuts** (uses kAddTreasury, 2.2): buttons "+$1B", "+$10B", "+$100B" ('georgeww') and "+-$1T (trumpme)".
The trumpme sign is chosen on the **submitter** with `std::random_device` and goes in the payload.

**X3 kPutin 0x0702 [M]** `{u16 playerCvp}`. For i = 1..`region_max_index` **inclusive** (vanilla skips the last index): if bit i
is set in `*(u64**)(P+off_war_bitset)`, write u16 region_i+0x1AAEA, +0x1AAEC and +0x1AAEE = P.idx. Those are the AI target
words [M]. UI: "Make all enemies target <country>". Optionally pair it with the eventnow toggle.

**X4 kDemocracy 0x0703** `{u16 cvp (0 = every region; host only)}`. For each region with state not 0 or 5 and govtype elective
(`*(u8*)(world + world_off_govtype_table + gov*0x138) & 2`, where gov = the CVP field `governmenttype`, region+0x1C):
set u32 `region+off_electiondate` = `*current_day`. This mirrors 'cheat democracy' minus its flag bit, which is a separate
toggle (word 2, bit 0x1). The Government page shows the same button for a single country.

**X5 Single-player console (L, SP only)**. A text box with history. On the UI thread: `cheats_allowed_flags |= 0x40`, then
`cheat_console(ui_game_obj, cmd)`. Disabled when `IsMultiplayer()`; the game no-ops it anyway (5232B0). Show the hint "In
multiplayer use the toggles above".

**X6 Reveal whole map (L)**. Toggle `display_flags` bit 0x20000 (`bfullmapshow`, a persisted option). If `*map_view_obj` is
non-null, call its vtbl+0x28 with `(obj, [obj+0x2C] with bit 0x10000 matching, 0,0,0,0,0,0,1)`, exactly as 52507D..5250EB does.
Render only: no sync. In MP it is allowed only if `policy.flags & 2`. Clear it on unload if Paradox set it.

**X7 Victory, space and other console commands**: not implemented (section 6).

### 2.2 Countries page (`page_game_countries.cpp`)

The existing editor stays. Add these cards:

**C1 Treasury** `kAddTreasury 0x0104` `{u16 cvp, f64 delta}`. Apply: `|delta| <= 1e15`, finite;
`*(double*)(R+off_treasury) += delta`. UI: amount field plus quick buttons (+1B / +10B / +100B / custom); the existing
"Set" uses kSetField.

**C2 Product stocks** `kAddProducts 0x0105` `{u16 cvp, i8 product (-1 = all), f32 amount}`. For each product i (0..ProductCount-1)
where `*(float*)(*wmdata_ptr + 0x18 + i*0x84) > 0` (enabled): `float* s = R + off_product_block + i*product_stride;
*s = max(0, *s + amount)`. The cheat 'products' requires amount > 0; we allow negative but clamp the result to 0.

**C3 Know all countries** `kRevealRegions 0x0106` `{u16 cvp}`. For every region index i in 1..max, set bit i in the bitsets
at R+0x1A800 (discovered) and R+0x1A808 (known). Those are the pointer slots `off_treaty_bitsets + 0x8A*8 / 0x8B*8`;
allocate with `game_new(0x80)` if NULL. This is the devcheat effect at 5239CC [H for the fields]. Before coding, the
implementer must confirm in 5239CC that the slots are pointers (and not inline) [M].

**C4 Country modifiers** (kSetRegionMods / kSetRegionModValue, ModState):
* *Infinite money*: kModTreasuryFloor plus a value. The day enforcer (WP2) sets `treasury = max(treasury, floor)`.
* *Freeze approval*: kModFreezeApproval plus values. The day enforcer writes CVP fields `civapproval` +0x14B04 and
  `milapproval` +0x14B08, found by name through the field tables.
UI: switches with value fields. Each shows "(persistent, kept across days)".

**C5 Revolt** `kRevolt 0x020A` `{u16 targetCvp}` [M]. R = target.
1. `newIdx = revolt(R, 0, *(i32*)(R+0xA618), 4)`. The existing sig `revolt` is SpawnRebelRegion 766450.
2. If newIdx != 0 and newIdx != R.idx: `cmd_c6_set_rebel(region[newIdx], 1, R.idx, newIdx)`, then
   `declare_war(region[newIdx], 1, R.idx, 0, 0)`.
3. If the first call returns 0: call `revolt(R, 1, ...)` once and do nothing else (vanilla).
UI: in the territory card next to annex and liberate, behind a confirmation.

### 2.3 Diplomacy page (`page_game_diplomacy.cpp`)

Rename the relation kind 2 label "BelliRel / belligerence" to **"War Justification"** (verified +0x17F10 through localrelate[2]).
Layout: a pair picker (A, B), then the cards "Relations" (existing), "Treaties", "War & peace", "World standing" and
"Protections" (host).

**D1 Force treaty** `kSetTreaty 0x0501` `{u16 a, u16 b, u8 id, u8 enable, u8 flags}`. Flags: bit0 includePackaged, bit1
applyEffects, bit2 silent, bit3 oneWay.
Apply:
1. id must be 1..127. `rtreaties_table` rec = `*ptr + id*0x20`, and its `+0x10` heading must be non-null.
2. Both pointers must be non-null, with idx < 1024. When enabling, both states must be != 0.
3. Peace with a stale bit: if id==6 and enable and the pair is at war and treaty bit 6 is already set, first call
   `treaty(A,1,6,0,b,0,0,1)` (and B).
4. Call `treaty(A, 1, id, en, b, pk, fx, silent)`. Unless oneWay, also call `treaty(B, 1, id, en, a, pk, fx, silent)`.
**Exec-only (dl=1).** Never pre-pass.
UI: a treaty list from RTREATIES headings, with a "currently active" column (bit test on `off_treaty_bitsets`). Defaults:
mutual, pk=0, fx=0, silent=1. Warn with tooltips that pk=1 cascades (Alliance 1 pulls in 102, which pulls in 101 one-shot;
Research Cooperation 117 pulls in 116 tech share) and that fx=1 shifts relations world-wide. The ceasefire bitset at id 0x85
is why ids >= 0x80 are rejected.

**D2 Declare war** `kDeclareWar 0x0502` `{u16 a, u16 b, u8 noPenalty}`: `declare_war(A, 1, b, 1, np)`. directReverse=1 means
both war bits flip in the same slice. It is idempotent. Afterwards, read the war bit and report "refused" if it is not set.
The game refuses self-war, siblings and master/puppet pairs (6F39C8..6F3A9B).

**D3 Peace / ceasefire** `kMakePeace 0x0503` `{u16 a, u16 b, u8 kind}`. kind 0 = peace treaty (D1 logic, id 6, mutual,
silent, fx 0). kind 1 = ceasefire (id 3). kind 2 = end war only: `end_hostilities(A,1,b,1)` and `(B,1,a,1)`.
After kind 0, if a war bit is still set, fall back to kind 2. Warn that peace may move border hexes when the game options
22D79F4 & 0x80/0x100 are on.

**D4 World peace** `kWorldPeace 0x0504` `{u16 exceptCvp (0 = none)}` [H]. Sets the ModState cursor. The slice enforcer
(WP3) processes 256 ordered pairs (i<j) per slice. For each active pair at war (skip state 0/5) where neither side is the
excepted country's enemy filter (only when exceptCvp != 0): run kMakePeace kind 0 logic, silent. The cursor finishes and
deactivates itself. **Do not** copy the local-player filter of 'cheat peace' at 5259A0. The UI shows progress (i/max).

**D5 Cancel treaty** `kCancelTreaty 0x0505` `{u16 a, u16 b, u8 id (0xFF = all), u8 noPenalty, u8 mutual, u8 clearMessages}`.
`id==0xFF` calls `cancel_all_treaties(A,1,b,np,0)`; otherwise `cancel_treaty(A,1,b,id,np)` (skip id 0x5E). Then, if
clearMessages, `clear_dip_messages(A,1,b)`. Mutual repeats this for B to A.

**D6 Sanctions** `kSetSanction 0x0506` `{u16 a, u16 b, u8 enable}`. Skip if the bit already equals enable (bit b in
`*(u64**)(A+0xA610)`). Otherwise `set_sanction(A, 1, b, enable)`.

**D7 World Market membership** `kWorldMarketMember 0x0507` `{u16 cvp, u8 join}`. Skip if `(R+off_wm_member & 1) == join`
(the leave path is not guarded by the game). Otherwise `set_wm_membership(R, 1, join)`. Joining costs treasury, as in the
native action.

**D8 World standing** `kSetIntegrity 0x0508` `{u16 cvp, u8 which, f32 v}`. which 0 = `off_treaty_integrity` (0..1), 1 =
`off_treaty_integrity_mod` (-1..1), 2 = `off_world_integrity` (0..1). The value drifts back; persistent locks are not in scope.

**D9 Adjust War Justification** `kAdjustWarJustification 0x0509` `{u16 owner, u16 other, f32 delta (-10..10)}`.
Calls `adjust_war_justification(owner, otherIdx, delta)`. The UI explains that it also lowers Dip/Civ relations by delta/4
and delta*0.15, and that WJ is capped at 1.5 for deltas < 0.5.

**D10 War protection** `kSetWarProtection 0x050A` `{u16 a, u16 b (0 = nobody may declare war on a), u8 enable}` [H].
* b==0 toggles kModWarProtected on a. Otherwise it edits `warProtectPairs` (unordered pair).
* The DeclareWar hook (WP3) returns early when `target` is protected or the pair is listed.
* The day enforcer re-asserts the protection, because Colonize 7692F7 and Ceasefire-disable set war bits directly: for each
  protected pair that is at war in either direction, run kMakePeace kind 2 silently.

**D11 Relation lock** `kSetRelationLock 0x050B` `{u16 a, u16 b, u8 kind 0..2, f32 value, u8 enable, u8 symmetric}` [H].
The day enforcer writes the values with the same code path as kSetRelation.

**D12 Mass war** `kMassWar 0x050C` `{u16 target, u8 mode}` [H]. mode 0: every active region declares war on the target.
mode 1: the target declares war on everyone. A cursor handles 64 calls per slice, each `declare_war(X,1,y,1,1)`. Use it
instead of the O(n^2) 'cheat worldwar'.

**D13 AI accepts offers**: a shortcut toggle that sends kSetCheatBits word 2, bit 0x400 (2.1).

**Watchdog (WP3)**: register HashSection **"Diplomacy"** with one entry per active region. Each entry hashes the
dereferenced u64[16] behind:
* +0xA5F8, +0xA600, +0xA608
* +0x1A3B0 + t*8 for t = 1..127
* +0x1A7D8, +0x1A800, +0x1A808, +0x1A820, +0x1A828, +0x1A830
NULL hashes as zero. Never hash the pending block, +0x1D0/+0x1D4 or +0x1BAFC. The game's own checksum skips all of these.

### 2.4 Government page (NEW, `page_game_government.cpp`)

The layout is a country picker and then the cards *Leader & cabinet*, *Government type*, *AI behaviour*, *Military posture*,
*Conquest presets* and *Identity*.

**G1 Leader & cabinet view (read-only)**:
* People: `*people_table + idx*0xC8`, with 1 <= idx < `*people_count`.
* Leader: u16 R+0xAC; opposition: +0xAE.
* Cabinet: 6 records at `R + off_cabinet_person - 4 + d*0x10`, where +4 is the person idx (0 = vacant).
* Person fields: +4 type (2 leader candidate, 0 minister candidate), +0x28 flags (2 dead, 4 head of state, 8 excluded),
  +0x2D age, +0x3C picnum, +0x40 politics, +0x68 specialty mask, +0x84 AI stance.
Department names are unverified [L], so show "Dept 1..6" with the specialty mask until a runtime check is done.

**G2 Reshuffle** `kReshuffleCabinet 0x0601` `{u16 cvp, u8 ministersOnly}`. Skip state 0/5. Call
`rebuild_government(R, ministersOnly, 0)`. Then re-apply LockStance if it is set. With dl=0 it consumes the sim RNG, which
is deterministic because it runs in lockstep.

**G3 Appoint minister** `kAppointMinister 0x0602` `{u16 cvp, u8 dept 0..5, i32 person}`.
Validate: person is in range, type==0, `(flags & 0xE)==0`, and not seated in another dept of R.
Write `*(i32*)(R+off_cabinet_person+dept*0x10) = person`. Also write the same value at `-off_policy_applied+off_policy_pending`
(local UI copy; harmless). **Never set flag 0x4.**

**G4 Set leader** `kSetLeader 0x0603` `{u16 cvp, i32 person, u8 mode}`. Validate type==2 and not dead.
* mode 0 (native): `change_government(R, curGovtype, person, 0, [20]=0, [28]=1, [30]=1, [38]=1)`. This copies template
  767DCD; only r8d differs.
* mode 1 (direct): `person.flags |= 4; u16 R+0xAC = person; R+off_ai_stance = person+0x84`.

**G5 Change government type** `kChangeGovernment 0x0604` `{u16 cvp, u8 govtype, u8 mode, u8 applyEffects}`.
* mode 0 (full): `change_government(R, govtype, 0, applyEffects, 0, 1, 1, 1)`. It sets the election date to +4 years and may
  release colony status [M].
* mode 1 (light): write govtype to R+0x1C (CVP field), then `rebuild_government(R, 0, 1)`.
govtype must be 1..N, where the govtype row at `world+world_off_govtype_table+g*0x138` is in use. Bound N by the GOVT data
count; if that is not resolvable, restrict the UI to the values already present on some region [M].

**G6 Kill leader** `kKillLeader 0x0605` `{u16 cvp}` [H]. idx = u16 R+0xAC. If idx != 0: `people[idx].+0x28 |= 2`, then
`rebuild_government(R, 0, 0)`. The news event (`post_news_event`, id 0x65C) is optional: copy the args from 527F49.. or skip.

**G7 AI stance & agenda** `kSetAiStance 0x0606` `{u16 cvp, u8 stance (0..4 | 0xFF), u8 agenda (0..9 | 0xFF)}`. Writes u8
R+off_ai_stance and R+off_ai_stance-1. Names come from `ai_stance_names` (char*[5]). There is a "Lock" checkbox
(kModLockStance plus values); the day enforcer re-writes them, because RebuildGovernment and ChangeGovernment overwrite +0x1F.

**G8 DEFCON** `kSetDefcon 0x0607` `{u16 cvp, u8 v 0..4}`. Same clamp as cmd 0x80: if the war bitset `*(u64**)(R+off_war_bitset)`
intersects the 16 qwords at `*defcon_war_mask`, use max(v,2); otherwise min(v,3). Write i32 `R+off_defcon` and the pending
mirror `R+off_defcon-0xA500`. The UI shows "DEFCON 5-v" and labels that [M] until checked in game.

**G9 AI initiative** `kSetAiInitiative 0x0608` `{u16 cvp, u8 domainMask (bits 0..3: land, air, sea, 4th), u8 value 0..100}`.
Writes u8 `R+off_ai_initiative+i` and the pending mirror. The "Lock" checkbox uses kModLockInitiative.

**G10 Conquest presets / AI colonizes instead of annexing** `kSetConquestChoice 0x0609` `{u16 cvp, u16 targetCvp (0 = every
target), u8 choice 0 annex | 1 colonize | 2 liberate}`. Writes u8 `R+off_conquest_choice + t*0x28` for each target index t,
plus the pending mirror.
* MP: capitulation already follows these bytes (764ADF always takes the per-occupier loop at `capitulation_mp_loop`).
* SP: the AI-only path at 764ECB annexes regardless. That patch is out of scope; show "applies in multiplayer and when you
  are the conqueror".
* "AI colonizes instead of annexing" = kSetConquestChoice for every AI country with choice 1, plus kModAiColonize so the day
  enforcer re-writes them (cheap; covers loads).

**G11 Identity decision** `kRegionDecision 0x060A` `{u16 cvp, i16 x, i16 y, u8 flag, u8 action, u16 targetCvp}`.
Calls `region_decision_exec(R, 1, packed(x,y), flag, action, targetIdx)`. The UI exposes only **action 6 "adopt identity of
<target>"** and **action 7 "revert identity"** [M]. Actions 0..5 are hidden [L].

**G12 Rename** `kRenameRegion 0x060B` `{u16 cvp, str name (1..63 bytes, printable)}`. Copy the name into a local buffer and call
`region_set_name(R, buf, nullptr)`. **Never** pass `*(char**)(R+off_region_name)`: it is freed before it is copied. Display
comes from `region_display_name`.

**G13 Flag** `kSetFlag 0x060C` `{u16 cvp, u16 flag (< 0x4000)}`. Writes u16 `R+off_flagnum`. The UI picker offers only flag
indices that some region already uses (+0x84 / +0x86 / +0x90), which guarantees a loaded image.

**G14 Map colour** `kSetColor 0x060D` `{u16 cvp, u32 argb}`. Writes u32 `R+off_region_color` with alpha forced to 0xFF.
The overlay may only refresh after a map-mode switch [M].

**G15 Election date**: the existing kSetField `electiondate` (+0x6C), plus a "Democracy now" button (kDemocracy for this cvp).

### 2.5 Military page (`page_game_military.cpp`)

**M1 Category tabs and sorting**. See section 3. Tabs: All | Land | Air | Naval | Missiles | Facilities | Other. The table can
be sorted by category, class, design, owner, strength, fuel, supply, experience and location. There is a "Group by
category" toggle with collapsible headers. This needs new `game::UnitInfo` fields (WP0): `branch` (u8 unit+`unit_off_branch`),
`aicat` (u8 +`unit_off_aicat`), `cls` (u8 Design+8), `reserve` (+0x1CC bit0), `building` (+0x1CC bit1), `inTransport`
(+0x138 != 0).

**M2 Spawn (extended)** `kSpawnUnitsEx 0x0304` `{u16 cvp, u16 design, u16 count 1..200, i16 x, i16 y, u8 flags, f32 exp,
f32 strengthFrac}`. Flags: 1 reserve, 2 veteran, 4 fullSupply, 8 defaultHex.
Apply:
1. design must be in 1..`design_max_id`, with a name and not NoBuild (`Design+design_off_flags_f0 & 0x1000000`).
2. Refuse facilities (`Design+design_off_flags_ec & 1`) and point to Map > Place facility.
3. defaultHex means pass packed 0 with reserve=0.
4. `Unit* out[count]` must be zeroed. Call `spawn_units(R, design, count, packed, reserve, veteran, out, fullSupply, 0, 0)`.
   **a10 is always 0**, because it submits native commands.
5. For each non-null out[i]: if exp >= 0, set +0xA0 = clamp(exp, 0, 5). If strengthFrac >= 0, `unit_set_strength(u, 1,
   frac * +0x94)`.
Missile designs (EC & 2) return one stockpile unit; the UI says so. The old kSpawnUnits stays for compatibility.

**M3 Batch unit operations**. These work on the checked rows. An "Import game selection" button copies the game's own selected
units (`selected_units` list on the UI thread; node vtbl[1] returns the Unit*; read the ids).
* **Change owner** `kUnitsChangeOwner 0x0305` `{u16 newOwnerCvp, ids}` [H]. For each live unit:
  1. `f = +0x1CC`. If `(f & 3) == 2`, save +0x1CC and +0x214 and clear bit1 in both.
  2. Call `unit_change_owner(u, newIdx, 0, 0, [20]=0)`. These args are copied from call site 703F26.
  3. Restore the saved bits.
  4. Count successes by reading +0x1E. Units with cargo or inside a transport are untested [M], so warn.
* **Set field** `kUnitsSetField 0x0306` `{u8 kind, f32 value, ids}`. Kinds:
  * 0 health/strength: `unit_set_strength(u,1,clamp(v,0,max))`
  * 1 fuel, 2 supply: 0..cap
  * 3 efficiency 0..1.2, 4 experience 0..5, 5 morale 0..1.2
  * 6 panic: +0xB0 = 0 or 1.0
  * 7 armour upgrade: u8 +0xDC = 0..3
  After kinds 3/4/5: if `!(+0x1CC & 1)`, call `unit_set_strength(u,1,u->str)` to refresh +0x3C/+0x40; otherwise clear
  +`unit_off_combat_cache` bit 0x10000.
* **Destroy** `kUnitsDestroy 0x0307` `{ids}`: `destroy_unit(u, 0)`. Permission: own units, or host.
* **Teleport** `kUnitsTeleport 0x0308` `{i16 x, i16 y, ids}` [M]. Mirror 'cheat beammeup': `remove_unit_from_hex(*(u+0x148),
  u)`, then `move_unit_to_hex(u, <qword at HexRef+0x20 of the target hex>, 0, 0)`. The implementer must disassemble the
  beammeup site to confirm whether arg2 is the qword value {packed, idx} or a pointer, and must refuse naval units on land
  hexes and the reverse.

**M4 Decimate** `kDecimate 0x030A` `{u16 cvp, u8 mode, u8 killPercent 1..100}` [H]. mode 0 = units of countries at war with cvp
(darran). mode 1 = cvp's own units (darren part).
1. Under `unit_list_lock`, walk the list.
2. Skip facilities (+0xF4 & 0x2000) and dead units (+0xF4 & 0x8000).
3. Owner test: owner bit set in `*(u64**)(R+off_war_bitset)` (mode 0), or owner == R (mode 1).
4. Roll `Mix64(seq, unitId) % 100 < killPercent` (no game RNG).
5. **Collect** the ids first, then call `destroy_unit` outside the walk.

**M5 Best-in-class reinforcements** `kSpawnBestUnits 0x030B` `{u16 cvp, u8 perClass 1..20}`. For class c in 0..19:
1. `stat = darran_stat_table[c]`; skip if < 0.
2. Pick the design with max `*(float*)(D+0x84+stat*4)` among designs with `*(u8*)(D+8) == c`, a non-null name, not NoBuild
   and not a facility. **Reset the best design per class** (fixes the vanilla carry-over bug).
3. `region_capital_hex(R, &packed, *(u8*)(D+0x12))`.
4. `spawn_units(R, d, perClass, packed, 0, 1, nullptr, 1, 0, 0)`.

**M6 Per-country unit modifiers** (ModState flags via kSetRegionMods). These are switches on the country card with an
explanation tooltip each. WP4 implements the enforcers and hook handlers:

| Flag | Mechanism | Hook |
|---|---|---|
| Invincible | ApplyLosses handler: if the owner (target+0x1E) is flagged, return 0.0f and skip the original. Bypasses still exist (Kill 7E5C80 from AI fuel exhaustion and scuttle, 7BCB02 cargo losses, events 7469E0), so the UI says "combat damage only" and suggests pairing it with No resupply | ApplyLosses |
| NoResupply ("no supply/fuel needed") | (a) Unit-AI wrappers: on entry, if the owner is flagged, snapshot +0x80/+0x84 and +0x18 (id); on exit, if the id is unchanged and not dead, write back max(cur, snap). (b) A slice enforcer every 15 slices runs the existing RefillGuarded caps (fuel = str*Design+0x78, supply = str*Design+0x80) for flagged owners. Global alternative: the GMC magicresupply bit (2.1) | 8 AI fns + slice |
| FastMove (x3) | Wrappers on ComputeMovement and the 8 AI fns: if the owner is flagged, `prev = _interlockedbittestandset(cheat_flags, 10)`, call the original, restore bit 10 to prev (nest-safe). In MP the slice enforcer forces bit 10 to the global value every slice | ComputeMovement + AI fns |
| OneDayBuild | CreateUnit post-hook: if `!InLoadGame()` and the result unit's owner is flagged and +0x1CC & 2: `+0x98 = min(+0x98, 1.5f)` | CreateUnit |
| BuildAnyDesign | CanRegionBuildDesign handler (1.5) | CanRegionBuildDesign |
| MaxStats | Day enforcer: for flagged owners' units, +0x9C=1.2, +0xA0=5.0, +0xA4=1.0, +0xB4=1.0, then refresh as in M3 | day |
| AutoReinforce | Day enforcer: live, deployed (+0x1CC bit0 clear), not carried (+0x138==0), strength < max: `unit_set_strength(u,1,max)` | day |
| InstantConstruction [M, experimental] | Day enforcer: for flagged owners' units with +0x1CC bit0 set, `unit_set_strength(u,1,max)`; the daily processor 76EE40 then completes them (7762DE..776365). Needs a runtime check | day |

**M7 Minimum hex supply** `kSetMinHexSupply 0x0803` `{u8 level}` [H]. Slice enforcer, every 60 slices: for every cell of the
primary map, `cell[+hexcell_off_supply] = max(cur, level)`. The meaning of cell+5 is [M], so the label reads "Minimum supply
level on every hex (0-255)".

**M8 Refill** (existing kRefillUnits): unchanged.

### 2.6 Map page (`page_game_map.cpp`)

Add a brush tool: single hex, radius r, or rectangle. It collects `(x,y)` on the UI thread, sends at most 4096 per command,
and chunks larger selections. Modes: Owner (existing kPaintHexes), Terrain, Resource, Population, Loyalty, Road, Rail,
Facility. A readout shows the hovered hex's terrain, resources, pop, loyalty and transport slots, decoded per the RE layout.

**P1 Paint terrain** `kPaintTerrain 0x0205` `{u8 t 0..31, u8 unitPolicy (0 refuse occupied hexes, 1 destroy units there),
hexes}`. Per hex (primary map only):
1. `old = cell[6] & 0x1F`. nav(t) = `*(u8*)(*terrain_table + t*0x308 + 0x70) & 1`.
2. land to nav: for each present slot s (`(cell[0xD] >> 4s) & 3`), call `transport_remove(ref, s)`.
3. Units on the hex (global unit walk, matched by x,y): policy 0 skips the hex; policy 1 collects them for `destroy_unit`.
4. `cell[6] = (cell[6] & 0xE0) | t`.
No recalc exists. The UI warns that AI pathing may lag until reload and that facilities on new water stay. The terrain names
follow DEFAULT.TERX order (0 Plains .. 31 OORT; list in the RE findings).

**P2 Raw resources** `kSetHexResource 0x0206` `{u8 product 0..7, u8 level 0..3, hexes}`:
`w = *(u16*)(extra+2); w = (w & ~(3<<2p)) | (lvl<<2p)`. The product names (Agri, Rubber, Timber, Petroleum, Coal, Ore,
Uranium, Electric) are [M]. The levels are read when a facility is built.

**P3 Population** `kSetHexPopulation 0x0207` `{u32 pop, hexes}`.
* Encode: `v = pop; e = 0; while ((v & 0xFFFF0000) && e < 3) { v >>= 4; ++e; } if (v > 0xFFFF) v = 0xFFFF;
  stored = (v & 0xFFFC) | e`.
* Decode: `(s & 0xFFFC) << (s&2 ? 8 : 0) << (s&1 ? 4 : 0)`.
* Bookkeeping: `d = decode(new) - decode(old)`. Region = owner `cell+0`; skip if 0. Then add d to +0x14B48, +0x14B5C and
  +0x1BB7C. If `!(cell[8] & 0x40)`, also add it to +0x14B54 and +0x1BB84 (all floats, list order) [M].

**P4 Loyalty** `kSetHexLoyalty 0x0208` `{u16 regionCvp (0 = none), hexes}`: u16 `cell+2` = idx.

**P5 Roads / rails** `kTransport 0x0209` `{u8 op, u16 regionCvp, u8 force, hexes as an ordered path}`. op: 0 build road,
1 build rail, 2 remove, 3 destroy, 4 repair.
* Build: consecutive path hexes must be neighbours (direction d from `hex_dir_dx` / `hex_dir_dy_even` / `hex_dir_dy_odd`, odd
  x uses dyOdd, with wrap). For each pair:
  1. `build_transport(refA, 1, NewUnitId(), regionIdx, design, d, 0, 1.0f, 1)`, then refB with dir 5-d.
     design = `*(u16*)(*wmdata_ptr + wm_off_road_design / wm_off_rail_design)`. r8d (seq) reaches BuildFacility only as
     the bridge facility's unit id. Follow rule 1.1.6: one NewUnitId() per call, made inside apply. An unused id is
     harmless. Never pass a value taken from the submitter.
  2. After each call, also clear incomplete inline: `cell[0xD] &= ~(s ? 0x40 : 4); cell[0xC] = cell[0xD]; cell[9] |= 0xF0`.
  3. If al==0 and force: use the low-level fallback `transport_start_slot(ref,1,s,design)` +
     `transport_set_segment(ref,1,s,seg,d,1)` + inline complete. This places no bridge.
* Remove: `transport_remove(ref, s)` for present slots. Never use `transport_clear_hex` alone.
* Destroy and repair: inline bit ops (destroy `|= s?0x80:8`; repair clears destroyed and incomplete and sets cell[9] |= 0xF0),
  then copy D into C.
* Map 0 only. Permission O when every hex is owned by the source region; otherwise H.

**P6 Place facility / bridge** `kBuildFacility 0x020B` `{u16 ownerCvp, u16 design, i16 x, i16 y, i8 slot (-1 auto), u8 flags}`.
Flags: 1 instant, 2 withContainer, 4 ignoreOwner.
Apply:
1. design must be a facility (EC&1) and not NoBuild.
2. If withContainer: pick the container design from Design+0x124 bits 8/4/2/1, mapped to `wm_off_container_design8/4/2/1`
   (fallback `_default`). If the hex lacks it, build the container first with its own `NewUnitId()`.
3. `build_facility(ref, 1, NewUnitId(), ownerIdx, design, 1.0f, 0, instant ? 1.0f : 0.0f, slot, ignoreOwner, &out)`.
4. If instant and out and (out+0x1CC & 2): `out+0x90 = out+0x94`. It completes on the next daily tick.
The bridge design is `*(u16*)(*wmdata_ptr + wm_off_bridge_design)`. Report al==0 as "refused by game rules (terrain, hex
requirements, one-per-hex)". The cost and validation side effects of apply=1 are unaudited [M].

### 2.7 Technology page (`page_game_tech.cpp`)

**T1 Grant tech** `kGrantTech 0x0403` `{u16 cvp, u16 tech, u8 closeNode}`. tech must be 1..`*tech_count`-1. Call
`grant_tech(R, tech)` (prerequisites are recursive). If closeNode: under `research_list_lock`, walk the region's research
list (`world + world_off_research_heads + idx*24`, next +0x10) for node +0x1C==1 and +0x18==tech, then
`complete_research(R, node)`. Finish with `world_recalc(&world, -1)`. Never call `find_research_node` from a non-sim thread.

**T2 Revoke tech** `kRevokeTech 0x0404` `{u16 cvp, u16 tech}`. **Strict range 1..count-1**: tech 0 would wipe design bits.
Copy event 757D3E:
1. Find the kind-1 node (key = node+0x2C).
2. `research_cancel_node(R,0,key,0)` and `(R,1,key,0)`.
3. `revoke_tech(R, tech, 1)`, then recalc.
The UI previews the cascade (dependent techs and designs).

**T3 Grant all up to level** `kGrantTechLevel 0x0405` `{u16 cvp, u8 maxLevel (0 = all)}`. For t in 1..count-1 with Tech+0 > 0
and (maxLevel==0 or u8 Tech+1 <= maxLevel): `grant_tech`. Then one recalc. Never write Tech+0x30 (the global e=mc2 side
effect).

**T4 Unlock design** `kUnlockDesign 0x0406` `{u16 cvp, u16 design}`. Build a zeroed 0x30-byte node with +0x18 = design and
+0x1C = 2. Call `complete_research(R, &node)`, then `grant_design_techreqs(R)`, then recalc.

**T5 Lock design** `kLockDesign 0x0407` `{u16 cvp, u16 design}`. btr bit R.idx in `*(u64**)(D + design_off_known_bitset)`.
Cancel a queued kind-2 node (both words). Recalc. Existing units stay.

**T6 Copy known** `kCopyKnown 0x0408` `{u16 src, u16 dst, u8 designs, u8 techs, u8 copyRegionFlags}`. Save `*(u64*)(dst+0x40)`
and call `copy_known_tech(src, dst, designs, techs)`. Unless copyRegionFlags is set, restore the saved value. Then recalc.

**T7 Research locks** `kSetResearchLock 0x0409` `{u16 cvp, u8 kind 1 tech | 2 design, u16 id, u8 enable}` [H]. ModState list.
* The CompleteResearch hook cancels locked nodes.
* The day enforcer runs only if the bit is set: `revoke_tech(R,t,1)` or the design btr, then a single recalc.
* The UI shows a lock icon per row.

### 2.8 Fields page (`page_game_fields.cpp`)

**F1 Game rules (GMC) editor** [H]. The GMC section of the field tables (host settings block 0x22D79D0 =
`cheats_allowed_flags - 0x1C`) is shown read-only today. Make numeric and bit fields editable. Rather than a new command, this
reuses `kSetCheatBits` for words 3/4 when the field lies at +0x20/+0x24. Other GMC fields: **read-only** (out of scope).
Never touch 22D79EC bit 0x40.

**F2 Offsets reference**: the page should also list the new signature groups (Cheats, UnitMods, Map, SpawnTech, Government,
Diplomacy) with their resolved values. The data comes from sigs, so this is display only.

### 2.9 Multiplayer page (`page_multiplayer.cpp`)

* **N1 Host policy card** (kSetPolicy): category checkboxes, "clients may edit any country", "allow map reveal". Shown
  read-only to clients.
* **N2 Paradox state card**: lists the active modifiers (global and per region), with buttons "Re-send state to everyone"
  (kModStateSnapshot) and "Clear all modifiers" (host).
* **N3 Cheat hygiene card**: shows each cheat word, its owned mask and the live value, with a warning when they differ.
* **N4 Watchdog**: the new sections "Diplomacy", "Paradox state" and "Globals" appear automatically.
* **N5 Event log**: permission refusals ("host only", "not your country") are logged on every PC.

### 2.10 Overview page (`page_game_overview.cpp`)

**O1** A "Your nation: active modifiers" chip row (read from ModState), with links to the page that controls each one.
**O2** Sidebar order (ui.cpp, WP0): Game: Overview, Countries, Government, Diplomacy, Military, Map, Technology, Cheats,
Fields; Multiplayer; Tools.

---------------------------------------------------------------------------------------------------------------------

## 3. Unit classification rule (Military page sorting)

Verified: CreateUnit copies `unit+0x225 = Design+0x12` (6ECE99) and `unit+0x224 = Design+0xD` (6ECEA8).
Func 73E6A0 sets `Design+0xD = class_branch_table[class]` and `Design+0x12 = (class == 8) ? 4 : class_branch_table[class]`,
where class = u8 `Design+0x8`.
`class_branch_table` (0xCD6B50) = int32[28] {0,0,0,0,0,0,0, 1,1,1,1,1,1,1,1, 2,2,2,2,2,2, 0, 3,3,3,3,3, 0}.

```
Category Classify(unit):
  if (u32(unit+0xF4) & 0x2000) or Design(unit).class == 21   -> Facility   (test FIRST: class 21 maps to branch 0)
  b = u8(unit + unit_off_branch)   (fallback: u8(Design+0x12))
  b == 0 -> Land        (classes 0-6, 27)
  b == 1 -> Air         (classes 7, 9-14; includes helicopters)
  b == 4 -> Missile     (class 8)  - "Air" when only 4 buckets are wanted
  b == 2 -> Naval       (classes 15-20)
  b == 3 -> Other       (classes 22-26; no milclass name)
  else   -> Other
Sort key: (category order Land, Air, Naval, Missile, Other, Facility), then class (Design+8), then design name,
then strength descending.
Sub-labels: "Reserve" if +0x1CC bit0, "Building" if +0x1CC bit1, "Embarked" if +0x138 != 0.
Class names: milclass_names char*[22], filled at runtime: read only after the scenario has loaded and the pointers are non-null.
```

---------------------------------------------------------------------------------------------------------------------

## 4. MP behaviour summary

| Kind | Features | Mechanism |
|---|---|---|
| One-shot lockstep edit | C1-C3, C5, D1-D3, D5-D9, G2-G14, M2-M5, P1-P6, T1-T6, X3, X4 | 0x7A53 command; apply on the sim thread on every PC at the same slice, dl=1 |
| Persistent replicated modifier | C4, D4 (cursor), D10, D11, D12 (cursor), G7/G9/G10 locks, M6, M7, T7, X1 | ModState changed by lockstep command; enforced by slice/day enforcers and sim-thread hooks; snapshot after load/join; hashed by the watchdog |
| Local only (L) | X5 SP console, X6 map reveal, all read-only views | no sync; map reveal gated by host policy |
| Refused in MP | launchattack, becomeregion, raw console | local-player dependency or local switch |

---------------------------------------------------------------------------------------------------------------------

## 5. Hook and enforcement order per slice (all PCs)

1. The game's slice events (792450, dl==0) run first. Our slice callback then runs on the same thread with the sim lock held.
2. If `InLoadGame()`, return. On the first slice after a load or start, the host enqueues kModStateSnapshot. Clients do
   nothing special.
3. WP1: cheat words.
4. WP3: peace/war cursors.
5. WP4: NoResupply refill (slice % 15 == 0).
6. WP5: min hex supply (slice % 60 == 0).
7. sync::OnSimSlice (checkpoint hashing), already present. It must stay **after** the enforcers so hashes see the
   enforced state.

Day enforcers, in this order: WP2 (treasury floor, approval, stance, initiative, conquest), WP3 (war protection, relation
locks), WP4 (MaxStats, AutoReinforce, InstantConstruction), WP6 (research locks), then one `world_recalc` if any
enforcer flagged a change.

---------------------------------------------------------------------------------------------------------------------

## 6. Infeasible, deferred or low-confidence (do NOT build now)

| Feature | Reason |
|---|---|
| Spawn units embarked in a transport / carrier | cmd 0x167 to 7B0780 is only a candidate "attach" order [L]. Hand-writing cargo links (+0x130/+0x138) corrupts hex lists. Workaround: spawn on the carrier's hex or into reserve |
| Forge native DIPOFFER (cmd 0xB4) | The offer text grammar is not mapped. kSetTreaty covers the need deterministically |
| launchattack in MP | AI 961F0 clears it only for the LOCAL player (31A6CB), which is non-deterministic. SP only, through the console. An MP version would need an identical patch of 31A6CB on all PCs: out of scope |
| becomeregion / switch played country | It is a local switch of 18494E0/18494EC/18495F8/1849600 plus UI (6DDB90). Inherently per-PC |
| 'cheat shielded' as invincibility | +0xF8 bit 0x10 only gates a naval firing mode. Use kModInvincible |
| Per-player dipaccept | Only the global flag exists, and site 1 covers one treaty class. The site 2 semantics are [M] |
| Same-slice facility completion | It needs 73EDD0/73F650 internals [M]. Use next-day completion (P6 instant) |
| Instant build by clamping daysLeft only | No +0x98 countdown exists; completion is driven by strength. Only OneDayBuild (copying the native cheat) and the experimental InstantConstruction are offered |
| Minister department names | The dept-to-name mapping is unproven [L]. Show the index and the specialty mask |
| cmd 0x183 actions 0/1/4 (colonize/liberate/annex variants) | Province-record iteration not traced [L]. Use the existing kAnnex/kLiberate/kColonize |
| branson / bezos / gates, satellite / maxsat, populate / depopulate, killeveryone, instantwin, lightyear / anomaly / blueskies, done / eventclear, voyager / enterprise, stranded, increaseday | Signatures verified, semantics not re-traced. Some (victory, space, clock) are global game-flow changes. Defer until traced. `weather_clear_a`, `space_program_step`, `victory_*` and `world_off_space_stage` are in sigs_features.ini for that later work |
| Map colour redraw | The map overlay refresh function is unknown. The colour shows after a map-mode switch |
| AI colonize in the SP AI-only capitulation path | Needs a code patch at 764ECB that changes colony inheritance (767DF0 conqueror 0 vs r15). Out of scope; MP already works |
| Damage immunity against all sources | Kill 7E5C80 has 23 callers, including legitimate disband/scuttle paths. Detouring it would break orders |
| Unit speed above x3 | The elapsed multiplier is untested and also speeds fuel use and timers |
| ApplyWorldReaction direct use | The argument semantics are only partly decoded. Use the named integrity fields |

---------------------------------------------------------------------------------------------------------------------

## 7. Implementation split (parallel agents, no shared files)

**Merge order:** WP0 first. WP1-WP7 then run in parallel. Each WP owns exactly the files listed. A WP that needs something
from another WP's file asks for it instead of editing that file.

| WP | Owner files (create or edit) | Content |
|---|---|---|
| **WP0 Foundation** | `src/game/edits.h` (full enum of 1.2 plus **all** public declarations of section 2, so later WPs never touch it), `src/game/edits.cpp` (Register calls the area registrars; permission rules for existing commands), **new** `src/game/edits_detail.h`, **new** `src/game/mods.h/.cpp` (ModState, 0x0801-0x0804, 0x0901, enforcer dispatch, "Paradox state" + "Globals" hash sections), **new** `src/game/hooks_ext.h/.cpp` (all detours of 1.5, handler setters, LoadGame depth, OnSimThread), `src/net/sync.h/.cpp` + `src/game/hooks_game.cpp` (sourceRegion plumbing), `src/game/game.h` + `game.cpp` (UnitInfo fields of 2.5 M1), `src/ui/ui.cpp` (page registration and order), **new** empty stubs `src/ui/page_game_government.cpp` and `src/ui/page_game_cheats.cpp` (Register functions plus a placeholder draw), `data/sigs.ini` (merge docs/sigs_features.ini verbatim under a "Features" banner; re-run verify_sigs) | Section 1, 2.10 O2 |
| **WP1 Cheats** | **new** `src/game/edits_cheats.cpp` (0x0701-0x0703, cheat-word slice enforcer), `src/ui/page_game_cheats.cpp` | 2.1 |
| **WP2 Countries + Government** | **new** `src/game/edits_country.cpp` (0x0104-0x0106, 0x020A, C4 day enforcer), **new** `src/game/edits_government.cpp` (0x0601-0x060D, G7/G9/G10 day enforcer), `src/ui/page_game_countries.cpp`, `src/ui/page_game_government.cpp` | 2.2, 2.4 |
| **WP3 Diplomacy** | **new** `src/game/edits_diplomacy.cpp` (0x0501-0x050C, DeclareWar handler, cursors, day enforcer, "Diplomacy" hash section), `src/ui/page_game_diplomacy.cpp` | 2.3 |
| **WP4 Military** | **new** `src/game/edits_units.cpp` (0x0304-0x030B, M6 hook handlers + enforcers, the M7 enforcer stays with WP5), `src/ui/page_game_military.cpp` | 2.5, 3 |
| **WP5 Map** | **new** `src/game/edits_map.cpp` (0x0205-0x0209, 0x020B, min hex supply enforcer), `src/ui/page_game_map.cpp` | 2.6, M7 |
| **WP6 Technology** | **new** `src/game/edits_tech.cpp` (0x0403-0x0409, CompleteResearch handler, research-lock day enforcer), `src/ui/page_game_tech.cpp` | 2.7 |
| **WP7 MP / Fields / Overview UI** | `src/ui/page_multiplayer.cpp`, `src/ui/page_game_fields.cpp`, `src/ui/page_game_overview.cpp` | 2.8, 2.9, 2.10 O1 |

Untouched by everyone except WP0: `src/core/*`, `src/render/*`, `watch.cpp`, `actions.cpp`, `fields.cpp`. WP0 may move helpers
out of edits.cpp but must keep the existing commands' behaviour and payloads byte-identical.

Every WP must:
1. Look up every address through `sigs::Get("<name>")` from sigs_features.ini and grey out the feature when it is missing.
2. Wrap each game call in SEH (actions.cpp style).
3. Re-validate every payload field in apply.
4. Write a `describe` for the event log, in the style "Declared war: Germany -> France".
5. Never write game memory from UI code.

Test checklist per WP: SP apply works; an MP two-PC run shows a matching watchdog for 10 game days after each feature; a load
mid-session re-applies modifiers; a client is refused per policy, and the refusal is logged on both PCs.

---------------------------------------------------------------------------------------------------------------------

## 8. Signatures (docs/sigs_features.ini)

There are 176 entries, all `required = 0`, all verified (1 match, expected v1348 value). By group:

* **Cheats (48)**:
  * console and globals: cheat_console, ui_game_obj, cheats_allowed_flags, cheat_flags, cheat_flags2, cheat_dip_flags,
    game_flags2, game_flags3, display_flags, map_view_obj
  * consumer sites: onedaybuild_site, allunit_site, endday_site, dipaccept_site1/2, spy007_site, breakground_site,
    eventnow_site, moreoffers_site, nomove_site, launchattack_clear_site
  * other: can_build_design, world_off_govtype_table, global_rng_state/lock, sim_rng_state, wmdata_ptr, current_day,
    cmd_c6_set_rebel, world_off_region_milstate, destroy_unit, region_capital_hex, darran_stat_table, set_sanction,
    special_region_ptr, selected_units, ui_selected_design, region_recalc_pop, post_news_event, center_view_on_region,
    victory_flag, victory_bitset, weather_clear_a, space_program_step, world_off_space_stage, message_list_head,
    world_off_region_offers, **load_game** (new in this pass: `83 25 ? ? ? ? E1 45 33 D2`, resolve -0x2F, giving 0xBE9260)
* **UnitMods (25)**: unit_ai_scheduler, world_off_ai_sched_lists, 8 unit_ai_* targets, unit_apply_losses, unit_fire,
  unit_compute_movement, unit_set_strength, unit_set_max_strength, day_unit_processor, hexcell_off_supply,
  unit_change_owner, unit_transfer_production, select_group, unit_off_branch, unit_off_aicat, class_branch_table,
  milclass_names, unit_off_combat_cache
* **Map (16)**: hex_dir_dx/dy_even/dy_odd, transport_remove, hex_select (UI only), build_transport, transport_set_segment,
  transport_start_slot, transport_set_incomplete, transport_set_destroyed, transport_clear_hex, wm_off_rail/road/bridge_design,
  build_facility, cmd_build_facility
* **SpawnTech (30)**: grant_tech, revoke_tech, complete_research, copy_known_tech, grant_design_techreqs,
  research_cancel_node, research_add_node, find_research_node, research_list_lock, world_off_research_tail/count,
  world_off_reserve_pools, region_off_last_design / research_target_design / last_tech / research_target_tech,
  tech_off_prereq1, design_off_known_bitset, design_off_flags_ec/f0, unit_off_days_left, unit_off_build_flags,
  facility_activate, facility_activate2, spawn_missile_stock, wm_off_container_design8/4/2/1/_default
* **Government (30)**: people_table, people_count, off_cabinet_person, rebuild_government, off_policy_applied/pending,
  policy_block_size, change_government, off_electiondate, off_ai_stance, ai_stance_names, off_defcon, off_defcon_block,
  cmd_create_country, off_ai_initiative, off_roe_block, off_conquest_choice(_block), capitulation_ai_annex_site,
  capitulation_mp_loop, annex_colonies, conquest_option_flags, region_decision_exec, region_set_name, region_display_name,
  off_region_name, off_flagnum, off_region_color, off_treasury, **defcon_war_mask** (new in this pass, 0x1849518)
* **Diplomacy (27)**: treaty_fn, rtreaties_table, off_alliance_bitset(_pending), off_pending_cmd_count, region_commit_pending(_fn),
  declare_war(_fn), end_hostilities(_fn), off_ceasefire_bitset, cancel_treaty(_fn), cancel_all_treaties(_fn),
  clear_dip_messages(_fn), adjust_war_justification(_fn), off_treaty_integrity(_mod), off_world_integrity, world_reaction,
  set_wm_membership(_fn), off_wm_member

De-duplication applied (one name per target): leader_table becomes people_table; kill_leader becomes rebuild_government;
pending_resync becomes region_commit_pending_fn; gmc_magicresupply becomes game_flags3 (bit 4); unit_kill_call becomes
destroy_unit; selected_units_head becomes selected_units; wm_data and the map wmdata_ptr variant become wmdata_ptr;
cmd120_facility_thunk becomes cmd_build_facility; facility_init_strength becomes unit_set_strength; cheat_flags_*_ref and
cheat_flags_F3AF80 become cheat_flags; the dip_cheat_flags variant becomes cheat_dip_flags; the diplomacy off_defcon variant
becomes the government off_defcon.

Not re-added because data/sigs.ini already has them: tech_table, tech_count, world_recalc, create_unit, spawn_units, treaty,
revolt, find_unit_by_id, unit_id_counter, slice_events (= slice_event_call), region_max_index (= ai_sched_country_max),
event_build_facility_counter_site (= unit_id_counter).

**Note for WP0:** the cheats RE walks the unit list from `[0x1F17CD0]` with next at +8. data/sigs.ini calls 0x1F17CD0
`unit_list_tail` and 0x1F17CD8 `unit_list_head` (next +0x10). Both are directions of the same doubly linked list. Do not
rename the existing sigs, but iterate with the existing ForEachUnit.

The [treaty] desc in data/sigs.ini should gain the verified argument list (see `treaty_fn`): a desc-only change, done by WP0
during the merge. The relation sig descs "(medium confidence)" should be raised to high, and belli renamed to "war
justification".

Regenerate or verify: `python -P .research/features_spec/build.py` (writes docs/sigs_features.ini and checks every entry
against a merged temp copy of data/sigs.ini).
