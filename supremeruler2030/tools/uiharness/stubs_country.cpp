// Harness stubs for the Countries (2.2) and Government (2.4) areas of edits.h: treasury / products /
// reveal / revolt submitters, and a fake government model (people, cabinet, government types, AI
// stance, DEFCON, initiative, flag and colour). WP2 owns this file.
#include "game/edits.h"
#include "game/game.h"
#include "stubs_common.h"

#include <algorithm>
#include <string>

using namespace harness::fake;

namespace sc::edits {
namespace {
constexpr int kPeople = 160;   // person indices 1..159

const char* const kFirst[] = {"Woodrow", "Herbert", "Raymond", "Georges", "Wilhelm", "Theobald", "Nikolai", "Sergei",
                              "Mehmed", "Enver", "Antonio", "Vittorio", "Eduardo", "Alfonso", "Karl", "Istvan",
                              "Takashi", "Okuma", "Yuan", "Sun", "David", "Edward", "Paul", "Louis"};
const char* const kLast[] = {"Wilson", "Asquith", "Poincare", "Clemenceau", "Bethmann", "Tirpitz", "Romanov", "Witte",
                             "Talaat", "Pasha", "Salandra", "Orlando", "Dato", "Romanones", "Tisza", "Berchtold",
                             "Hara", "Shigenobu", "Shikai", "Yat-sen", "Lloyd", "Grey", "Hymans", "Botha"};

std::string PersonName(int i) {
    const uint32_t h = Hash(static_cast<uint32_t>(i), 300);
    return std::string(kFirst[h % 24]) + " " + kLast[(h >> 8) % 24];
}
} // namespace

// ---------------------------------------------------------------- Countries (2.2)
bool AddTreasury(int region, double delta, std::string*) { RecordEdit("AddTreasury %d %+g", region, delta); return true; }
bool AddProducts(int region, int product, float amount, std::string*) {
    RecordEdit("AddProducts %d %d %g", region, product, static_cast<double>(amount));
    return true;
}
bool RevealRegions(int region, std::string*) { RecordEdit("RevealRegions %d", region); return true; }
bool Revolt(int region, std::string*) { RecordEdit("Revolt %d", region); return true; }

// ---------------------------------------------------------------- Government (2.4) reads
bool ReadPerson(int person, PersonInfo& out) {
    if (person <= 0 || person >= kPeople) return false;
    const uint32_t h = Hash(static_cast<uint32_t>(person), 301);
    out = PersonInfo{};
    out.index = person;
    out.type = person % 3 == 0 ? 2 : 0;
    out.flags = person % 37 == 0 ? 2u : 0u;
    out.age = 38 + static_cast<int>(h % 35);
    out.picnum = static_cast<int>(h % 120);
    out.politics = static_cast<int>((h >> 7) % 10);
    out.specialty = 1u << ((h >> 12) % 6);
    out.aiStance = static_cast<int>((h >> 16) % 5);
    out.name = PersonName(person);
    return true;
}

std::vector<PersonInfo> People(int type) {
    std::vector<PersonInfo> out;
    for (int i = 1; i < kPeople; ++i) {
        PersonInfo p;
        if (ReadPerson(i, p) && (type < 0 || p.type == type)) out.push_back(p);
    }
    std::stable_sort(out.begin(), out.end(), [](const PersonInfo& a, const PersonInfo& b) {
        return (a.flags & 2u) < (b.flags & 2u);   // living first
    });
    return out;
}

bool ReadGovernment(int region, GovernmentInfo& out) {
    if (!Active(region)) return false;
    const uint32_t r = static_cast<uint32_t>(region);
    out = GovernmentInfo{};
    out.valid = true;
    out.leader = 3 * (1 + static_cast<int>(Hash(r, 310) % 50));
    out.opposition = 3 * (1 + static_cast<int>(Hash(r, 311) % 50));
    for (int d = 0; d < kCabinetSize; ++d)
        out.cabinet[d] = (region == kPlayer && d == 4) ? 0 : 1 + static_cast<int>(Hash(r, 320 + static_cast<uint32_t>(d)) % (kPeople - 1));
    out.govType = 1 + static_cast<int>(Hash(r, 312) % 8);
    out.aiStance = static_cast<int>(Hash(r, 313) % 5);
    out.aiAgenda = static_cast<int>(Hash(r, 314) % 10);
    out.defcon = region == kPlayer ? 1 : static_cast<int>(Hash(r, 315) % 5);
    for (int i = 0; i < 4; ++i) out.initiative[i] = 20 + static_cast<int>(Hash(r, 330 + static_cast<uint32_t>(i)) % 70);
    // Day numbers share the game clock's unit; every fourth country holds no elections (0).
    out.electionDate = (region % 4 == 3) ? 0 : game::DayNumber() + 30 + static_cast<int32_t>(Hash(r, 316) % 1400);
    out.flag = static_cast<uint16_t>(region * 2 + 1);
    out.color = 0xFF000000u | (Hash(r, 317) & 0x00FFFFFFu);
    out.displayName = game::RegionName(region);
    return true;
}

int GovTypeCount() { return 8; }
bool GovTypeValid(int govType) { return govType >= 1 && govType <= GovTypeCount(); }
std::string GovTypeName(int govType) {
    static const char* const k[] = {"", "Democracy", "Constitutional monarchy", "Absolute monarchy", "Republic",
                                    "Military junta", "Communist state", "Theocracy", "Colonial administration"};
    return GovTypeValid(govType) ? k[govType] : "Government " + std::to_string(govType);
}
std::string AiStanceName(int stance) {
    static const char* const k[] = {"Peaceful", "Defensive", "Neutral", "Aggressive", "Belligerent"};
    return stance >= 0 && stance < 5 ? k[stance] : std::string("Unknown");
}
std::string AiAgendaName(int agenda) {
    static const char* const k[] = {"Balanced", "Economic", "Expansionist", "Isolationist", "Militarist",
                                    "Diplomatic", "Technological", "Colonial", "Revanchist", "Opportunist"};
    return agenda >= 0 && agenda < 10 ? k[agenda] : std::string("Unknown");
}
int ConquestChoiceOf(int region, int target) {
    if (!Active(region) || !Active(target)) return -1;
    return static_cast<int>(Hash(static_cast<uint32_t>(region), static_cast<uint32_t>(target), 340) % 3);
}
std::vector<uint16_t> FlagsInUse() {
    std::vector<uint16_t> out;
    for (int i = 1; i < CountryCount(); ++i) out.push_back(static_cast<uint16_t>(i * 2 + 1));
    return out;
}

// ---------------------------------------------------------------- Government submitters
bool ReshuffleCabinet(int region, bool ministersOnly, std::string*) {
    RecordEdit("ReshuffleCabinet %d %d", region, ministersOnly ? 1 : 0);
    return true;
}
bool AppointMinister(int region, int dept, int person, std::string*) {
    RecordEdit("AppointMinister %d dept %d person %d", region, dept, person);
    return true;
}
bool SetLeader(int region, int person, int mode, std::string*) { RecordEdit("SetLeader %d %d mode %d", region, person, mode); return true; }
bool ChangeGovernment(int region, int govType, int mode, bool applyEffects, std::string*) {
    RecordEdit("ChangeGovernment %d %d mode %d fx %d", region, govType, mode, applyEffects ? 1 : 0);
    return true;
}
bool KillLeader(int region, std::string*) { RecordEdit("KillLeader %d", region); return true; }
bool SetAiStance(int region, int stance, int agenda, std::string*) { RecordEdit("SetAiStance %d %d %d", region, stance, agenda); return true; }
bool SetDefcon(int region, int value, std::string*) { RecordEdit("SetDefcon %d %d", region, value); return true; }
bool SetAiInitiative(int region, uint8_t domainMask, int value, std::string*) {
    RecordEdit("SetAiInitiative %d mask 0x%X = %d", region, domainMask, value);
    return true;
}
bool SetConquestChoice(int region, int target, int choice, std::string*) {
    RecordEdit("SetConquestChoice %d %d = %d", region, target, choice);
    return true;
}
bool RegionDecision(int region, int x, int y, int flag, int action, int targetRegion, std::string*) {
    RecordEdit("RegionDecision %d (%d, %d) flag %d action %d target %d", region, x, y, flag, action, targetRegion);
    return true;
}
bool RenameRegion(int region, std::string_view name, std::string*) {
    RecordEdit("RenameRegion %d %.*s", region, static_cast<int>(name.size()), name.data());
    return true;
}
bool SetFlag(int region, int flag, std::string*) { RecordEdit("SetFlag %d %d", region, flag); return true; }
bool SetColor(int region, uint32_t argb, std::string*) { RecordEdit("SetColor %d 0x%08X", region, argb); return true; }
} // namespace sc::edits
