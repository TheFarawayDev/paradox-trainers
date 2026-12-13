# Changelog

All notable changes to Paradox by thefarawaydev
(https://github.com/TheFarawayDev/paradox-trainers).

## 1.1.0 - 2026-12-12

Target game build: Supreme Ruler 2030 12.1.1376 (PE timestamp 0x6B09C8BC).

1.1.0 does not sync with 1.0.0 in multiplayer. Every player must update.

### New pages

- **Government.** Shows the head of state, the opposition leader and the cabinet. You can appoint a
  leader (by the game's rules or directly), remove the leader, appoint ministers, reshuffle the
  cabinet or form a new government. You can change the government type (full change or type only),
  set the election date or hold elections now. AI stance and agenda, DEFCON and AI initiative per
  branch can each be locked. Conquest presets (annex, colonize, liberate) include "AI colonizes
  instead of annexing". Identity covers rename, flag, map colour, and adopting or reverting an
  identity.
- **Cheats.** Game-wide cheat switches, grouped as construction, time and events, military,
  diplomacy and experimental. One-shot cheats: add money, make enemies target a country, hold
  elections in one or every country. A local whole-map reveal (this PC only). A single-player
  console for the game's own cheat commands.

### Countries

- Add or remove treasury, with quick amounts of $1B, $10B and $100B.
- Add to every product stockpile at once. The result never goes below zero.
- Make every country known to a country.
- Start a revolt in a country.
- Country modifiers: Infinite money (a treasury floor) and Freeze approval. Both are enforced
  every game day.

### Diplomacy

- Sign or end any treaty, with options for both sides, packaged treaties, world reaction and
  silent mode. A table shows which treaties are in force.
- Declare war (optionally with no penalty). Make peace by peace treaty, ceasefire or ending the war.
  Cancel one treaty or every treaty.
- Sanctions, World Market membership, treaty integrity, integrity modifier and world integrity.
- Adjust war justification. The relation formerly labelled "belligerence" is now called "War
  justification".
- Protections: no war with a country, keep two countries at peace, and relation locks. All are
  enforced every game day.
- World peace and mass war, run in bounded steps per game minute with a progress display.
- AI accepts offers shortcut.

### Military

- The unit table has category tabs (All, Land, Air, Naval, Missiles, Facilities, and Other when
  present). You can sort it by category, class, design, owner, location, health, fuel and supply,
  and group it by category with collapsible headers.
- Batch operations on selected units: health, efficiency, experience, morale, fuel and supply,
  panic, armour upgrade, change owner, move to a hex and destroy. "Game selection" imports the
  units selected in the game.
- Extended spawning: count, placement on a hex or the default hex, reserve, veteran, full supply,
  experience and strength.
- Best units per class, refill every unit, and decimate (a country's enemies or its own units).
- Per-country unit modifiers: Invincible (combat damage only), No resupply needed, Fast movement,
  One-day construction, Build any design, Max morale, efficiency and experience, Instant
  reinforcement, and the experimental Instant construction.

### Map

- Hex brush: single hex, radius or rectangle. Large selections are sent in chunks.
- New edit modes: terrain, raw resources, population, loyalty, roads and rails (build, remove,
  destroy, repair), and facilities and bridges.
- Hex details for the hovered and the selected hex.
- Minimum supply level on every hex.

### Technology

- Grant a technology, optionally closing its research node. Revoke a technology; the page shows
  how many designs the revoke also removes.
- Grant every technology up to a level.
- Unlock or lock a unit design.
- Copy known technologies and designs from another country.
- Block research of a technology or a design, enforced every game day.

### Fields, Overview, Multiplayer sync

- Fields: the game rules block can be edited for the rule bits Paradox knows to be safe (synced).
  The page also lists the feature signature groups with their resolved values.
- Overview: an "Active modifiers" row for your nation and the game-wide modifiers.
- Multiplayer sync: new cards for the host policy, the Paradox state (with "Re-send to everyone"
  and "Clear all modifiers") and cheat hygiene.

### Multiplayer behaviour

- **Paradox state.** Persistent modifiers are kept in a replicated state. It changes only
  through lockstep commands and is enforced on the simulation thread of every PC in a fixed
  order. The order is cheat words, then diplomacy cursors, resupply and hex supply each game
  minute, then the daily enforcers, and the watchdog checkpoint last. The host re-sends the
  state after every save load and when a player joins.
- **Host policy.** The host chooses which areas other players may edit, whether they may edit
  countries other than their own, and whether they may reveal the map locally. The defaults allow
  every area except Cheats and Country modifiers, for the player's own country only. Global
  actions (annex, liberate, colonize, map painting, world peace, mass war, protections, locks) are
  host only. Every PC decides with the same replicated inputs, so a refused command changes
  nothing anywhere and is logged on every PC.
- **Cheat hygiene.** In multiplayer the game's global cheat bits are held at the value set
  through Paradox on every PC, so a local console toggle cannot desync the match. In single
  player Paradox only holds bits it has changed, so the game's own console keeps working.
- **Watchdog.** New hash sections: Diplomacy, Paradox state and Globals.
- **Determinism.** Random effects (decimate) use a Paradox hash of the command sequence and the
  unit id, never the game's random number generators. New unit and facility ids are made inside
  the apply step on every PC. Every new hook passes straight through off the simulation thread
  and while a save is loading.
- Refused in multiplayer: "launchattack", switching the played country, raw console commands.

### Signatures

- 176 new signatures (all optional). `data/sigs.ini` now has 316 entries: 314 resolve against
  12.1.1376 and 2 are manual literals. A feature whose signatures do not resolve is greyed out.

### Other

- New UI kit (cards, forms, columns, tables, segmented controls) used by every page. Layouts are
  checked at 100% and 125% scale and at the minimum window size.
- The Segmented control falls back to natural label widths when one label would not fit an equal
  share.
- Version 1.1.0 is shown in the sidebar, in Settings and in the launcher's file version.

### Known limitations

- Department names in the cabinet are not identified yet, so departments are numbered.
- The new map colour shows after a map-mode switch.
- Conquest presets apply in multiplayer and when the chosen country is the conqueror. In single
  player the computer's own conquests still annex.
- Revoke tech calls the game's revoke without design clean-up and clears the design bits itself.
  This is intentional and differs from the spec's literal call.
- Not built (see `docs/FEATURES_SPEC.md` section 6): spawning units inside a transport, forged
  diplomatic offers, launchattack in multiplayer, switching the played country, per-player AI
  acceptance, same-slice facility completion, victory, space and clock console commands, unit
  speed above x3, and protection against every damage source.
