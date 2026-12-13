// Harness stubs for the Cheats area (edits.h "Cheats", FEATURES_SPEC 2.1): the X1 whitelist (same table as
// src/game/edits_cheats.cpp), live cheat words with the MP hygiene enforcement simulated from the fake
// ModState, the single-player console and the local map reveal. WP1 owns this file.
#include "game/edits.h"
#include "game/game.h"
#include "game/mods.h"
#include "stubs_common.h"

using namespace harness::fake;

namespace sc::edits {
namespace {
// Raw words as the game would hold them (single player: allunit + magic resupply + mutual defence on).
uint32_t g_words[kCheatWordCount] = {0x00000002u, 0x00000000u, 0x00000080u, 0x00000000u, 0x00000004u};
bool g_reveal = false;
} // namespace

const std::vector<CheatBit>& CheatBits() {
    static const std::vector<CheatBit> bits = {
        {kWordCheatFlags, 0x2, "Build any unit design",
         "Every country can build every unit design, whatever its technology.", false, false, true},
        {kWordCheatFlags, 0x4, "One-day construction",
         "New units and facilities finish building in about a day, for every country.", false, false, true},
        {kWordCheatFlags, 0x8, "Freeze time",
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
    static const char* const k[kCheatWordCount] = {"cheat_flags", "cheat_flags2", "cheat_dip_flags", "game_flags2", "game_flags3"};
    return word >= 0 && word < kCheatWordCount ? k[word] : "unknown";
}
bool CheatWordAvailable(int word) { return word >= 0 && word < kCheatWordCount; }

// What the enforcer would leave in game memory: owned bits at their enforced value, the rest untouched.
uint32_t CheatWordLive(int word) {
    if (!CheatWordAvailable(word)) return 0;
    const mods::ModState s = mods::Snapshot();
    const uint32_t owned = s.global.ownedMask[word];
    return (g_words[word] & ~owned) | (s.global.value[word] & owned);
}

bool SetCheatBits(int word, uint32_t mask, uint32_t value, std::string*) {
    RecordEdit("SetCheatBits %s mask 0x%X value 0x%X", CheatWordName(word), mask, value);
    if (CheatWordAvailable(word)) g_words[word] = (g_words[word] & ~mask) | (value & mask);
    return true;
}
bool Putin(int playerRegion, std::string*) { RecordEdit("Putin %d", playerRegion); return true; }
bool Democracy(int region, std::string*) { RecordEdit("Democracy %d", region); return true; }

bool ConsoleAvailable(std::string* why) {
    if (game::IsMultiplayer()) {
        if (why) *why = "In multiplayer use the toggles above";
        return false;
    }
    return true;
}
bool RunConsoleCommand(const char* command, std::string*) { RecordEdit("Console %s", command ? command : ""); return true; }
bool MapRevealAvailable(std::string*) { return true; }
bool MapRevealed() { return g_reveal; }
bool SetMapReveal(bool on, std::string*) {
    RecordEdit("SetMapReveal %d", on ? 1 : 0);
    g_reveal = on;
    return true;
}
} // namespace sc::edits
