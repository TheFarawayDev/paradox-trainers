// Harness stubs for the Diplomacy area of edits.h (FEATURES_SPEC 2.3): treaty list and states,
// sanctions, world market, standing, war justification and every diplomacy submitter. WP3 owns this file.
#include "game/edits.h"
#include "game/game.h"
#include "stubs_common.h"

#include <algorithm>
#include <cmath>

using namespace harness::fake;

namespace sc::edits {

const std::vector<TreatyInfo>& Treaties() {
    static const std::vector<TreatyInfo> t = [] {
        const char* names[] = {"Non-aggression pact", "Mutual defence", "Military access", "Trade agreement",
                               "Research exchange", "Peace treaty", "Ceasefire", "Alliance", "Embassy exchange",
                               "Open borders", "Fishing rights", "Naval limitation", "Arms embargo", "Economic union",
                               "Intelligence sharing", "Guarantee of independence"};
        std::vector<TreatyInfo> out;
        int id = 1;   // dense ids 1..8 (peace treaty = 6, as in the game), sparse after that
        for (const char* n : names) {
            out.push_back({id, n});
            id += id < 8 ? 1 : 1 + static_cast<int>(Hash(static_cast<uint32_t>(id), 400) % 3);
        }
        return out;
    }();
    return t;
}

bool TreatyActive(int a, int b, int id) {
    if (!Active(a) || !Active(b) || a == b) return false;
    const uint32_t lo = static_cast<uint32_t>(std::min(a, b)), hi = static_cast<uint32_t>(std::max(a, b));
    if (game::AtWar(a, b)) return false;
    return Hash(lo, hi, 410 + static_cast<uint32_t>(id)) % 4 == 0;
}
bool Sanctioned(int a, int b) { return Active(a) && Active(b) && a != b && Hash(static_cast<uint32_t>(a), static_cast<uint32_t>(b), 420) % 11 == 0; }
bool IsWorldMarketMember(int region) { return Active(region) && Hash(static_cast<uint32_t>(region), 421) % 5 != 0; }
bool ReadStanding(int region, StandingInfo& out) {
    if (!Active(region)) return false;
    out.valid = true;
    out.treatyIntegrity = static_cast<float>(0.35 + Unit01(static_cast<uint32_t>(region), 422) * 0.65);
    out.treatyIntegrityMod = static_cast<float>((Unit01(static_cast<uint32_t>(region), 423) - 0.5) * 0.1);
    out.worldIntegrity = static_cast<float>(0.2 + Unit01(static_cast<uint32_t>(region), 424) * 0.8);
    return true;
}
float WarJustification(int a, int b) { return game::Relation(a, b, 2); }

bool SetTreaty(int a, int b, int id, bool enable, uint8_t flags, std::string*) {
    RecordEdit("SetTreaty %d %d id %d en %d flags 0x%X", a, b, id, enable ? 1 : 0, flags);
    return true;
}
bool DeclareWar(int a, int b, bool noPenalty, std::string*) { RecordEdit("DeclareWar %d %d np %d", a, b, noPenalty ? 1 : 0); return true; }
bool MakePeace(int a, int b, int kind, std::string*) { RecordEdit("MakePeace %d %d kind %d", a, b, kind); return true; }
bool WorldPeace(int exceptRegion, std::string*) { RecordEdit("WorldPeace except %d", exceptRegion); return true; }
bool CancelTreaty(int a, int b, int id, bool noPenalty, bool mutual, bool clearMessages, std::string*) {
    RecordEdit("CancelTreaty %d %d id %d np %d mutual %d clear %d", a, b, id, noPenalty ? 1 : 0, mutual ? 1 : 0, clearMessages ? 1 : 0);
    return true;
}
bool SetSanction(int a, int b, bool enable, std::string*) { RecordEdit("SetSanction %d %d %d", a, b, enable ? 1 : 0); return true; }
bool SetWorldMarketMember(int region, bool join, std::string*) { RecordEdit("SetWorldMarketMember %d %d", region, join ? 1 : 0); return true; }
bool SetIntegrity(int region, int which, float value, std::string*) {
    RecordEdit("SetIntegrity %d %d = %g", region, which, static_cast<double>(value));
    return true;
}
bool AdjustWarJustification(int owner, int other, float delta, std::string*) {
    RecordEdit("AdjustWarJustification %d %d %+g", owner, other, static_cast<double>(delta));
    return true;
}
bool SetWarProtection(int a, int b, bool enable, std::string*) { RecordEdit("SetWarProtection %d %d %d", a, b, enable ? 1 : 0); return true; }
bool SetRelationLock(int a, int b, int kind, float value, bool enable, bool symmetric, std::string*) {
    RecordEdit("SetRelationLock %d %d kind %d = %g en %d sym %d", a, b, kind, static_cast<double>(value), enable ? 1 : 0, symmetric ? 1 : 0);
    return true;
}
bool MassWar(int target, int mode, std::string*) { RecordEdit("MassWar %d mode %d", target, mode); return true; }
} // namespace sc::edits
