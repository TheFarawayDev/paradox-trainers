// Harness stubs for the Technology area of edits.h (FEATURES_SPEC 2.7): tech levels, known designs,
// cascade previews and the tech / design submitters. WP6 owns this file.
#include "game/edits.h"
#include "game/game.h"
#include "stubs_common.h"

using namespace harness::fake;

namespace sc::edits {

int TechLevel(int tech) { return tech >= 0 && tech < game::TechCount() ? 1 + tech / 40 : -1; }

bool DesignKnown(int region, int design) {
    if (!Active(region) || !game::DesignValid(design)) return false;
    const double share = region == kPlayer ? 0.7 : 0.35 + Unit01(static_cast<uint32_t>(region), 600) * 0.4;
    return Unit01(static_cast<uint32_t>(region), static_cast<uint32_t>(design), 601) < share;
}

std::vector<int> TechDependents(int tech) {
    std::vector<int> out;
    const int n = game::TechCount();
    if (tech < 0 || tech >= n) return out;
    const int count = static_cast<int>(Hash(static_cast<uint32_t>(tech), 602) % 5);
    for (int i = 1; i <= count && tech + i * 7 < n; ++i) out.push_back(tech + i * 7);
    return out;
}

std::vector<int> DesignsNeedingTech(int tech) {
    std::vector<int> out;
    for (const FakeDesign& d : DesignList())
        if (Hash(static_cast<uint32_t>(d.id), static_cast<uint32_t>(tech), 603) % 23 == 0) out.push_back(d.id);
    return out;
}

bool GrantTech(int region, int tech, bool closeNode, std::string*) { RecordEdit("GrantTech %d %d close %d", region, tech, closeNode ? 1 : 0); return true; }
bool RevokeTech(int region, int tech, std::string*) { RecordEdit("RevokeTech %d %d", region, tech); return true; }
bool GrantTechLevel(int region, int maxLevel, std::string*) { RecordEdit("GrantTechLevel %d <= %d", region, maxLevel); return true; }
bool UnlockDesign(int region, int design, std::string*) { RecordEdit("UnlockDesign %d %d", region, design); return true; }
bool LockDesign(int region, int design, std::string*) { RecordEdit("LockDesign %d %d", region, design); return true; }
bool CopyKnown(int src, int dst, bool designs, bool techs, bool copyRegionFlags, std::string*) {
    RecordEdit("CopyKnown %d to %d designs %d techs %d flags %d", src, dst, designs ? 1 : 0, techs ? 1 : 0, copyRegionFlags ? 1 : 0);
    return true;
}
bool SetResearchLock(int region, int kind, int id, bool enable, std::string*) {
    RecordEdit("SetResearchLock %d kind %d id %d en %d", region, kind, id, enable ? 1 : 0);
    return true;
}
} // namespace sc::edits
