// Version 1 wire pieces of the ModState serialisation (mods_state.cpp). mods.cpp uses them to hash
// the "Paradox state" watchdog section entry by entry with exactly the bytes a snapshot carries.
#pragma once

#include "game/mods.h"
#include "net/wire.h"

#include <cstdint>
#include <vector>

namespace sc::mods::wirefmt {
void WriteGlobal(wire::Writer& w, const GlobalMods& g);
void WriteRegion(wire::Writer& w, uint16_t cvp, const RegionMods& m);
void WriteWar(wire::Writer& w, const std::vector<WarProtectPair>& v);
void WriteRel(wire::Writer& w, const std::vector<RelationLock>& v);
void WriteRes(wire::Writer& w, const std::vector<ResearchLock>& v);
} // namespace sc::mods::wirefmt
