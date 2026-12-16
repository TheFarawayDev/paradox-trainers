// Cheats (FEATURES_SPEC 2.1, WP1): global cheat words, the MP cheat hygiene enforcer, kPutin, kDemocracy,
// and the local-only helpers (single-player console, map reveal).
//
// Commands (payloads little endian, wire::Writer raw mode):
//   kSetCheatBits 0x0701  u8 word (0..4), u32 mask, u32 value      Host. Whitelisted bits only.
//   kPutin        0x0702  u16 playerCvp                             Host. [M] AI target words.
//   kDemocracy    0x0703  u16 cvp (0 = every region)                Host for every region, Own for one.
//
// Cheat words and MP hygiene: ModState GlobalMods::ownedMask / value (mods.h). kSetCheatBits takes
// ownership of the bits it sets; the slice enforcer (first in the slice order) forces every owned bit
// to its value on every PC, touching only those bits with interlocked and/or, because the UI thread
// rewrites other bits of cheat_flags (prefs) with a plain read-modify-write. Single-player-only bits
// (launchattack) are never owned: the game clears that bit itself once the AI has used it, so it is
// written once and left to the game. Multiplayer refuses them.
//
// Local only (UI / game main thread, never synced): RunConsoleCommand (single player) and the map
// reveal (display_flags bit 0x20000 plus the map view refresh, exactly as 'cheat fullmapshow' does it).
#include "game/edits.h"
#include "game/edits_detail.h"
#include "game/game.h"
#include "game/mods.h"
#include "net/sync.h"
#include "net/wire.h"
#include "core/core.h"

#include <intrin.h>
#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace sc::edits {

namespace {
using namespace detail;

constexpr const char* kLog = "cheats";

// Signatures of the five cheat words, in CheatWord order.
constexpr const char* kWordSig[kCheatWordCount] = {"cheat_flags", "cheat_flags2", "cheat_dip_flags", "game_flags2", "game_flags3"};

constexpr uint32_t kFullMapShowBit = 0x20000;   // display_flags (prefs+0): bfullmapshow
constexpr uint32_t kMapViewRevealBit = 0x10000; // map view object +0x2C
constexpr uint64_t kMapViewFlagsOff = 0x2C;
constexpr uint64_t kMapViewRefreshSlot = 0x28;  // vtbl+0x28
constexpr uint32_t kCheatsAllowedBit = 0x40;    // cheats_allowed_flags

// kPutin: AI target words of an enemy region [M] (written by 'cheat putin' at 5270FB..52711E).
constexpr uint64_t kAiTargetOff[3] = {0x1AAEA, 0x1AAEC, 0x1AAEE};
// kDemocracy: GovType table row stride and the "elective" bit ('cheat democracy' at 528147..528157).
constexpr uint64_t kGovRowStride = 0x138;
constexpr uint8_t  kGovElective = 0x02;
constexpr uint64_t kGovTypeOffFallback = 0x1C;  // CVP govtype (movzx eax, byte [rdx+0x1C])
constexpr uint64_t kElectionDateFallback = 0x6C;

constexpr size_t kMaxConsoleCommand = 127;

std::atomic<bool> g_revealedByUs{false};

// ---------------------------------------------------------------- whitelist helpers
uintptr_t WordAddr(int word) {
    if (word < 0 || word >= kCheatWordCount) return 0;
    return SigAddr(kWordSig[word]);
}

uint32_t WhitelistMask(int word) {
    uint32_t m = 0;
    for (const CheatBit& b : CheatBits())
        if (b.word == word) m |= b.bit;
    return m;
}

uint32_t SinglePlayerOnlyMask(int word) {
    uint32_t m = 0;
    for (const CheatBit& b : CheatBits())
        if (b.word == word && b.singlePlayerOnly) m |= b.bit;
    return m;
}

const CheatBit* FindBit(int word, uint32_t bit) {
    for (const CheatBit& b : CheatBits())
        if (b.word == word && b.bit == bit) return &b;
    return nullptr;
}

// Clears 'clearMask' and sets 'setMask' with interlocked operations (bit-exact, never rewrites other bits).
bool InterlockedBits(uintptr_t addr, uint32_t clearMask, uint32_t setMask) {
    if (!addr) return false;
    __try {
        volatile long* p = reinterpret_cast<volatile long*>(addr);
        if (clearMask) _InterlockedAnd(p, static_cast<long>(~clearMask));
        if (setMask) _InterlockedOr(p, static_cast<long>(setMask));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Forces the owned bits of one word to their enforced value. Sim thread (enforcer, applies).
void EnforceWord(const mods::GlobalMods& g, int word) {
    const uint32_t owned = g.ownedMask[word];
    if (!owned) return;
    const uintptr_t addr = WordAddr(word);
    if (!addr) return;
    uint32_t cur = 0;
    if (!SafeRead(addr, cur)) return;
    const uint32_t want = g.value[word] & owned;
    if ((cur & owned) == want) return;
    InterlockedBits(addr, owned & ~want, want);
}

// Slice enforcer #1 (FEATURES_SPEC section 5): cheat words. Skipped while a game is loading, because
// load_game clears cheat_flags & 0x1E on entry; the first slice after the load re-asserts them.
void CheatWordEnforcer(uint32_t) {
    if (InLoadGame()) return;
    const mods::GlobalMods& g = mods::State().global;
    for (int w = 0; w < kCheatWordCount; ++w) EnforceWord(g, w);
}

// ---------------------------------------------------------------- kDemocracy helpers (any thread, reads)
struct DemocracyAccess {
    uintptr_t govTable = 0;      // world + world_off_govtype_table
    uintptr_t currentDay = 0;    // &g_Clock.day
    uint64_t  govTypeOff = kGovTypeOffFallback;
    uint64_t  electionOff = kElectionDateFallback;
};

bool LoadDemocracyAccess(DemocracyAccess& a) {
    a = DemocracyAccess{};
    if (!sigs::Ok("world_off_govtype_table") || !sigs::Ok("current_day") || !sigs::Ok("off_electiondate")) return false;
    const uintptr_t world = WorldAddr();
    if (!world) return false;
    a.govTable = world + static_cast<uintptr_t>(sigs::Get("world_off_govtype_table"));
    a.currentDay = SigAddr("current_day");
    a.electionOff = sigs::Get("off_electiondate");
    if (const game::Field* f = game::FindField("CVP", "govtype"); f && (f->type == 5 || f->type == 9)) a.govTypeOff = f->offset;
    return a.currentDay != 0 && a.electionOff != 0 && a.electionOff < 0x1BDD8;
}

bool Elective(const DemocracyAccess& a, uintptr_t region) {
    uint8_t gov = 0, flags = 0;
    if (!SafeRead(region + a.govTypeOff, gov)) return false;
    if (!SafeRead(a.govTable + static_cast<uintptr_t>(gov) * kGovRowStride, flags)) return false;
    return (flags & kGovElective) != 0;
}

int EnemyCount(int region) {
    int n = 0;
    const int maxIdx = game::RegionMaxIndex();
    for (int i = 1; i <= maxIdx && i < 1024; ++i)
        if (i != region && game::RegionActive(i) && (game::AtWar(i, region) || game::AtWar(region, i))) ++n;
    return n;
}

std::string BitLabel(int word, uint32_t bit) {
    if (const CheatBit* b = FindBit(word, bit)) return b->label;
    return Printf("%s bit 0x%X", CheatWordName(word), bit);
}

// ================================================================ kSetCheatBits
bool ApplySetCheatBits(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint8_t word = r.u8();
    const uint32_t mask = r.u32();
    const uint32_t value = r.u32();
    if (Malformed(r, error)) return false;
    if (word >= kCheatWordCount) { error = "unknown cheat word"; return false; }
    if (mask == 0) { error = "no cheat bits given"; return false; }
    if (value & ~mask) { error = "cheat value outside its mask"; return false; }
    if (mask & ~WhitelistMask(word)) { error = "this cheat bit cannot be changed"; return false; }
    if (!Permit(c, Rule::Host, kCatCheats, 0, error)) return false;
    const uint32_t spOnly = mask & SinglePlayerOnlyMask(word);
    if (spOnly && game::IsMultiplayer()) { error = "single player only"; return false; }
    const uintptr_t addr = WordAddr(word);
    if (!addr) { error = Printf("%s is unavailable on this PC", CheatWordName(word)); return false; }

    const uint32_t owned = mask & ~spOnly;
    if (owned) {
        mods::Edit([&](mods::ModState& s) {
            mods::GlobalMods& g = s.global;
            g.ownedMask[word] |= owned;
            g.value[word] = (g.value[word] & ~owned) | (value & owned);
        });
    }
    if (spOnly) {
        // Never owned: written once, the game consumes and clears it.
        mods::Edit([&](mods::ModState& s) {
            s.global.ownedMask[word] &= ~spOnly;
            s.global.value[word] &= ~spOnly;
        });
        if (!InterlockedBits(addr, spOnly & ~value, spOnly & value)) { error = "the game faulted"; return false; }
    }
    // Take effect at this slice on every PC (the enforcer would only catch up at the next one).
    EnforceWord(mods::State().global, word);
    return true;
}

std::string DescribeSetCheatBits(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint8_t word = r.u8();
    const uint32_t mask = r.u32();
    const uint32_t value = r.u32();
    if (!r.done() || word >= kCheatWordCount || mask == 0) return "Cheats (malformed)";
    std::string on, off;
    for (uint32_t bit = 1; bit != 0; bit <<= 1) {
        if (!(mask & bit)) continue;
        std::string& list = (value & bit) ? on : off;
        if (!list.empty()) list += ", ";
        list += BitLabel(word, bit);
    }
    std::string out;
    if (!on.empty()) out = "Cheat on: " + on;
    if (!off.empty()) out += (out.empty() ? "Cheat off: " : "; off: ") + off;
    return out;
}

// ================================================================ kPutin [M]
bool ApplyPutin(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    if (Malformed(r, error)) return false;
    const int player = RegionFromCvp(cvp, error, "country");
    if (!player) return false;
    if (!Permit(c, Rule::Host, kCatCheats, player, error)) return false;
    if (!sigs::Ok("off_war_bitset")) { error = "enemy targeting is unavailable on this PC"; return false; }
    const uint16_t pIdx = static_cast<uint16_t>(player);
    int changed = 0;
    // 1..max inclusive (the console cheat skips the last index).
    const int maxIdx = game::RegionMaxIndex();
    for (int i = 1; i <= maxIdx && i < 1024; ++i) {
        if (i == player || !game::RegionActive(i)) continue;
        if (!game::AtWar(i, player) && !game::AtWar(player, i)) continue;
        const uintptr_t R = RegionPtrFromIdx(i);
        if (!R) continue;
        bool ok = true;
        for (uint64_t off : kAiTargetOff) ok = SafeWrite(R + off, pIdx) && ok;
        if (!ok) { error = "the game faulted"; return false; }
        ++changed;
    }
    SC_INFO(kLog, "enemy focus: %d countries now target %s", changed, RegionLabel(cvp).c_str());
    if (changed == 0) { error = RegionLabel(cvp) + " is not at war with anyone"; return false; }
    return true;
}

std::string DescribePutin(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    if (!r.done()) return "Enemy focus (malformed)";
    return "Every enemy of " + RegionLabel(cvp) + " now targets it";
}

// ================================================================ kDemocracy
bool ApplyDemocracy(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    if (Malformed(r, error)) return false;
    int only = 0;
    if (cvp == 0) {
        if (!Permit(c, Rule::Host, kCatCheats, 0, error)) return false;
    } else {
        only = RegionFromCvp(cvp, error, "country");
        if (!only) return false;
        if (!Permit(c, Rule::Own, kCatGovernment, only, error)) return false;
    }
    DemocracyAccess a;
    if (!LoadDemocracyAccess(a)) { error = "elections are unavailable on this PC"; return false; }
    int32_t day = 0;
    if (!SafeRead(a.currentDay, day)) { error = "the game faulted"; return false; }
    int called = 0;
    const int maxIdx = game::RegionMaxIndex();
    const int from = only ? only : 1, to = only ? only : maxIdx;
    for (int i = from; i <= to && i < 1024; ++i) {
        if (!game::RegionActive(i)) continue;   // state 0 / 5 skipped
        const uintptr_t R = RegionPtrFromIdx(i);
        if (!R || !Elective(a, R)) continue;
        if (!SafeWrite(R + static_cast<uintptr_t>(a.electionOff), day)) { error = "the game faulted"; return false; }
        ++called;
    }
    if (only && called == 0) { error = RegionLabel(cvp) + " does not hold elections"; return false; }
    SC_INFO(kLog, "elections called in %d countries", called);
    return true;
}

std::string DescribeDemocracy(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    if (!r.done()) return "Elections (malformed)";
    return cvp == 0 ? std::string("Called elections in every country that holds them") : "Called elections in " + RegionLabel(cvp);
}

// ---------------------------------------------------------------- map reveal (main thread)
// Same steps as 'cheat fullmapshow' (52507D..5250EB): flip display_flags bit 0x20000, then let the map
// view re-read it through vtbl+0x28(obj, viewFlags with 0x10000 matching, 0, 0, 0, 0, 0, 0, 1).
bool RefreshMapView(bool on) {
    const uintptr_t slot = SigAddr("map_view_obj");
    if (!slot) return false;
    uintptr_t obj = 0;
    if (!SafeRead(slot, obj) || !obj) return true;   // no map view yet: the flag is read when it is created
    uint32_t viewFlags = 0;
    uintptr_t vtbl = 0, fn = 0;
    if (!SafeRead(obj + kMapViewFlagsOff, viewFlags) || !SafeRead(obj, vtbl) || !vtbl) return false;
    if (!SafeRead(vtbl + kMapViewRefreshSlot, fn) || !fn) return false;
    viewFlags = on ? (viewFlags | kMapViewRevealBit) : (viewFlags & ~kMapViewRevealBit);
    return SafeCallVoid(fn, obj, viewFlags, uint32_t{0}, uint32_t{0}, uint32_t{0}, uint64_t{0}, uint32_t{0}, uint32_t{0}, uint32_t{1});
}

// edits::Shutdown runs on the unload thread, not the game's main thread: only clear the persisted option
// and the view bit here (no call into the renderer). The map redraws without it at its next refresh.
void ShutdownMapReveal() {
    if (!g_revealedByUs.exchange(false)) return;
    const uintptr_t flags = SigAddr("display_flags");
    if (!flags) return;
    InterlockedBits(flags, kFullMapShowBit, 0);
    if (const uintptr_t slot = SigAddr("map_view_obj")) {
        uintptr_t obj = 0;
        if (SafeRead(slot, obj) && obj) InterlockedBits(obj + kMapViewFlagsOff, kMapViewRevealBit, 0);
    }
    SC_INFO(kLog, "map reveal switched off on unload");
}

} // namespace

// ================================================================ registration
namespace detail {
void RegisterCheatCommands() {
    const sync::CommandType types[] = {
        {kSetCheatBits, "Cheats", &ApplySetCheatBits, &DescribeSetCheatBits},
        {kPutin, "Enemy focus", &ApplyPutin, &DescribePutin},
        {kDemocracy, "Elections", &ApplyDemocracy, &DescribeDemocracy},
    };
    for (const auto& t : types) sync::RegisterCommand(t);
    mods::AddSliceEnforcer(&CheatWordEnforcer);
    AddShutdownHook(&ShutdownMapReveal);
    int words = 0;
    for (int w = 0; w < kCheatWordCount; ++w) words += WordAddr(w) ? 1 : 0;
    SC_INFO(kLog, "cheat commands registered (%d of %d cheat words resolved, console %s, map reveal %s)", words, kCheatWordCount,
            sigs::Ok("cheat_console") && sigs::Ok("ui_game_obj") ? "available" : "unavailable",
            sigs::Ok("display_flags") ? "available" : "unavailable");
}
} // namespace detail

// ================================================================ whitelist (2.1 X1)
const std::vector<CheatBit>& CheatBits() {
    // word, bit, label, help, experimental, singlePlayerOnly, defaultOwnedInMp (kMpDefaultOwned)
    static const std::vector<CheatBit> bits = {
        {kWordCheatFlags, 0x2, "Build any unit design",
         "Every country can build every unit design, whatever its technology.", false, false, true},
        {kWordCheatFlags, 0x4, "One-Day Construction",
         "New units and facilities finish building in about a day, for every country.", false, false, true},
        {kWordCheatFlags, 0x8, "Freeze Time",
         "Skips the daily simulation: economies, research and construction stop for everyone.", false, false, true},
        {kWordCheatFlags, 0x10, "Events fire immediately",
         "Scheduled game events trigger right away instead of waiting for their date.", false, false, true},
        {kWordCheatFlags, 0x20, "Instant production completion",
         "Work in progress completes at the next daily update.", false, false, true},
        {kWordCheatFlags, 0x40, "AI makes more offers",
         "Computer players send diplomatic offers more often.", false, false, true},
        {kWordCheatFlags, 0x80, "AI units do not move",
         "Units of computer players hold their positions.", false, false, true},
        {kWordCheatFlags, 0x100, "Reveal hidden units",
         "Every unit is visible to every country. This also changes what the AI sees.", false, false, true},
        {kWordCheatFlags, 0x400, "Triple movement speed",
         "All units move three times as fast.", false, false, true},
        {kWordCheatFlags, 0x1000, "AI air requests",
         "The game's airequest switch. Its effect has not been fully verified.", true, false, true},
        {kWordCheatFlags, 0x800, "AI launches an attack",
         "Computer players launch an attack on you once; the game clears it afterwards.", false, true, true},
        {kWordCheatFlags2, 0x40000000, "Covert operations always succeed",
         "Every covert operation succeeds.", true, false, true},
        {kWordCheatFlags2, 0x400000, "Sell off units",
         "The game's selloffunits switch. Its effect has not been fully verified.", true, false, true},
        {kWordCheatFlags2, 0x800000, "Revive all",
         "The game's reviveall switch. Its effect has not been fully verified.", true, false, true},
        {kWordCheatDipFlags, 0x400, "AI accepts diplomatic offers",
         "Computer players accept some types of diplomatic offers automatically.", false, false, true},
        {kWordCheatDipFlags, 0x80, "Mutual defence auto-join",
         "Allies with a mutual defence treaty join defensive wars automatically.", false, false, true},
        {kWordCheatDipFlags, 0x1, "Democracy flag",
         "The flag the game's democracy cheat sets. Its effect has not been fully verified.", true, false, true},
        {kWordGameFlags2, 0x2000000, "Speed lock",
         "Players cannot change the game speed.", false, false, true},
        {kWordGameFlags3, 0x2, "Charge",
         "Units attack without waiting for full readiness.", false, false, true},
        {kWordGameFlags3, 0x4, "Magic resupply",
         "Game rule: units are resupplied wherever they are.", false, false, false},
    };
    return bits;
}

const char* CheatWordName(int word) {
    return word >= 0 && word < kCheatWordCount ? kWordSig[word] : "unknown";
}

bool CheatWordAvailable(int word) { return WordAddr(word) != 0; }

uint32_t CheatWordLive(int word) {
    uint32_t v = 0;
    const uintptr_t a = WordAddr(word);
    return a && SafeRead(a, v) ? v : 0;
}

// ================================================================ submitters (UI thread)
bool SetCheatBits(int word, uint32_t mask, uint32_t value, std::string* why) {
    if (!GameReady(why)) return false;
    if (word < 0 || word >= kCheatWordCount) { SetWhy(why, "unknown cheat word"); return false; }
    if (!Need(CheatWordAvailable(word), "This cheat", why)) return false;
    if (mask == 0) { SetWhy(why, "no cheat bits given"); return false; }
    if (mask & ~WhitelistMask(word)) { SetWhy(why, "this cheat bit cannot be changed"); return false; }
    if ((mask & SinglePlayerOnlyMask(word)) && game::IsMultiplayer()) { SetWhy(why, "Single player only"); return false; }
    if (!CheckAllowed(kCatCheats, Rule::Host, 0, why)) return false;
    wire::Writer w;
    w.u8(static_cast<uint8_t>(word)).u32(mask).u32(value & mask);
    return Send(kSetCheatBits, w, why);
}

bool Putin(int playerRegion, std::string* why) {
    if (!GameReady(why)) return false;
    if (!Need(sigs::Ok("off_war_bitset"), "Enemy focus", why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(playerRegion, cvp, why, "country")) return false;
    if (!CheckAllowed(kCatCheats, Rule::Host, playerRegion, why)) return false;
    if (EnemyCount(playerRegion) == 0) { SetWhy(why, RegionLabelIdx(playerRegion) + " is not at war with anyone"); return false; }
    wire::Writer w;
    w.u16(cvp);
    return Send(kPutin, w, why);
}

bool Democracy(int region, std::string* why) {
    if (!GameReady(why)) return false;
    DemocracyAccess a;
    if (!Need(LoadDemocracyAccess(a), "Calling elections", why)) return false;
    uint16_t cvp = 0;
    if (region == 0) {
        if (!CheckAllowed(kCatCheats, Rule::Host, 0, why)) return false;
    } else {
        if (!RegionOk(region, cvp, why, "country")) return false;
        if (!CheckAllowed(kCatGovernment, Rule::Own, region, why)) return false;
        const uintptr_t R = game::RegionPtr(region);
        if (!R || !Elective(a, R)) { SetWhy(why, RegionLabelIdx(region) + " does not hold elections"); return false; }
    }
    wire::Writer w;
    w.u16(cvp);
    return Send(kDemocracy, w, why);
}

// ================================================================ local only (game main thread)
bool ConsoleAvailable(std::string* why) {
    if (!GameReady(why)) return false;
    if (game::IsMultiplayer()) { SetWhy(why, "In multiplayer use the toggles above"); return false; }
    return Need(sigs::Ok("cheat_console") && sigs::Ok("ui_game_obj") && sigs::Ok("cheats_allowed_flags"), "The console", why);
}

bool RunConsoleCommand(const char* command, std::string* why) {
    if (!ConsoleAvailable(why)) return false;
    if (!command) { SetWhy(why, "enter a command"); return false; }
    char buf[kMaxConsoleCommand + 1] = {};
    size_t n = 0;
    for (const char* p = command; *p; ++p) {
        const unsigned char ch = static_cast<unsigned char>(*p);
        if (ch < 0x20 || ch > 0x7E) { SetWhy(why, "use plain ASCII characters only"); return false; }
        if (n >= kMaxConsoleCommand) { SetWhy(why, Printf("at most %zu characters", kMaxConsoleCommand)); return false; }
        buf[n++] = static_cast<char>(ch);
    }
    while (n > 0 && buf[n - 1] == ' ') buf[--n] = '\0';
    size_t start = 0;
    while (start < n && buf[start] == ' ') ++start;
    if (start >= n) { SetWhy(why, "enter a command"); return false; }

    const uintptr_t console = SigAddr("cheat_console");
    const uintptr_t uiObj = SigAddr("ui_game_obj");
    const uintptr_t allowed = SigAddr("cheats_allowed_flags");
    game::SimLock lock;   // the console changes game state: never concurrently with a slice
    if (!InterlockedBits(allowed, 0, kCheatsAllowedBit)) { SetWhy(why, "the game faulted"); return false; }
    if (!SafeCallVoid(console, uiObj, static_cast<const char*>(buf + start))) { SetWhy(why, "the game faulted"); return false; }
    SC_INFO(kLog, "console: %s", buf + start);
    return true;
}

bool MapRevealAvailable(std::string* why) {
    if (!GameReady(why)) return false;
    if (!Need(sigs::Ok("display_flags") && sigs::Ok("map_view_obj"), "Map reveal", why)) return false;
    if (game::IsMultiplayer() && !game::IsHost() && !(mods::CurrentPolicy().flags & mods::kPolicyAllowMapReveal)) {
        SetWhy(why, "The host has not allowed map reveal");
        return false;
    }
    return true;
}

bool MapRevealed() {
    uint32_t v = 0;
    const uintptr_t a = SigAddr("display_flags");
    return a && SafeRead(a, v) && (v & kFullMapShowBit) != 0;
}

bool SetMapReveal(bool on, std::string* why) {
    // Switching it off is always allowed (also after the host withdrew the permission).
    if (on && !MapRevealAvailable(why)) return false;
    if (!on && !Need(sigs::Ok("display_flags"), "Map reveal", why)) return false;
    const bool was = MapRevealed();
    if (was == on) {
        if (!on) g_revealedByUs.store(false);
        return true;
    }
    const uintptr_t flags = SigAddr("display_flags");
    if (!InterlockedBits(flags, on ? 0 : kFullMapShowBit, on ? kFullMapShowBit : 0)) { SetWhy(why, "the game faulted"); return false; }
    if (!RefreshMapView(on)) SC_WARN(kLog, "map reveal: the map view could not be refreshed; it updates at its next redraw");
    g_revealedByUs.store(on);
    SC_INFO(kLog, "map reveal %s (local only)", on ? "on" : "off");
    return true;
}

} // namespace sc::edits
