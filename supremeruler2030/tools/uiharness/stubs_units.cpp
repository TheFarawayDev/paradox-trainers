// Harness stubs for the Military area of edits.h (FEATURES_SPEC 2.5): extended spawn, unit list
// actions, decimate, best units and the game's own selection. WP4 owns this file.
#include "game/edits.h"
#include "game/game.h"
#include "stubs_common.h"

using namespace harness::fake;

namespace sc::edits {

bool SpawnUnitsEx(int region, int design, int count, int x, int y, uint8_t flags, float experience, float strengthFrac,
                  std::string*) {
    RecordEdit("SpawnUnitsEx %d design %d x%d at %d,%d flags 0x%X exp %g str %g", region, design, count, x, y, flags,
               static_cast<double>(experience), static_cast<double>(strengthFrac));
    return true;
}
bool UnitsChangeOwner(int newOwner, const UnitIds& ids, std::string*) { RecordEdit("UnitsChangeOwner %d n=%zu", newOwner, ids.size()); return true; }
bool UnitsSetField(int kind, float value, const UnitIds& ids, std::string*) {
    RecordEdit("UnitsSetField %d = %g n=%zu", kind, static_cast<double>(value), ids.size());
    return true;
}
bool UnitsDestroy(const UnitIds& ids, std::string*) { RecordEdit("UnitsDestroy n=%zu", ids.size()); return true; }
bool UnitsTeleport(int x, int y, const UnitIds& ids, std::string*) { RecordEdit("UnitsTeleport %d,%d n=%zu", x, y, ids.size()); return true; }
bool Decimate(int region, int mode, int killPercent, std::string*) { RecordEdit("Decimate %d mode %d %d%%", region, mode, killPercent); return true; }
bool SpawnBestUnits(int region, int perClass, std::string*) { RecordEdit("SpawnBestUnits %d x%d", region, perClass); return true; }

// The game's selection: the first four land units of the player.
UnitIds GameSelectedUnits() {
    UnitIds out;
    game::ForEachUnit([&](const game::UnitInfo& u) {
        if (u.owner == kPlayer && u.category == game::UnitCategory::Land) out.push_back(u.id);
        return out.size() < 4;
    });
    return out;
}
} // namespace sc::edits
