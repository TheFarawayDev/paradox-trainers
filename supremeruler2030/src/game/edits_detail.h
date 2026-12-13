// Internal helpers shared by the edit command files (edits.cpp, mods.cpp, edits_*.cpp). Not for UI code.
// Implementation: edits.cpp (WP0). See FEATURES_SPEC 1.1 (determinism rules) and 1.6.
//
// Pattern for a new command (area files):
//   bool ApplyX(const sync::Command& c, std::string& error) {
//       if (!ApplyReady(error)) return false;
//       wire::Reader r(c.payload); ...read every field...; if (Malformed(r, error)) return false;
//       const int idx = RegionFromCvp(cvp, error); if (!idx) return false;
//       if (!Permit(c, Rule::Own, kCatCountries, idx, error)) return false;     // same result on every PC
//       ...validate ranges..., game::SimLock lock; SafeCall(...) / writes ...
//   }
//   sync::RegisterCommand({kX, "Name", &ApplyX, &DescribeX});   // from the area registrar
// Submitters (UI thread): GameReady, RegionOk, Allowed(...) / CheckAllowed, build the payload, Send().
#pragma once
#include "game/edits.h"
#include "game/game.h"
#include "net/sync.h"
#include "net/wire.h"

#include <excpt.h>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace sc::edits::detail {

// ---------------------------------------------------------------- area registrars (called by edits::Register,
// in this order; that order is also the enforcer order, see mods.h). Each lives in its area file.
void RegisterCheatCommands();        // edits_cheats.cpp      (WP1)
void RegisterCountryCommands();      // edits_country.cpp     (WP2)
void RegisterGovernmentCommands();   // edits_government.cpp  (WP2)
void RegisterDiplomacyCommands();    // edits_diplomacy.cpp   (WP3)
void RegisterUnitCommands();         // edits_units.cpp       (WP4)
void RegisterMapCommands();          // edits_map.cpp         (WP5)
void RegisterTechCommands();         // edits_tech.cpp        (WP6)
void RegisterWatchSections();        // watch.cpp

// Called by edits::Shutdown (unload), in registration order. For local-only state (map reveal...).
void AddShutdownHook(void (*fn)());

// ---------------------------------------------------------------- formatting (no UI dependency, ASCII only)
std::string Printf(const char* fmt, ...);
std::string FormatMoney(double v);           // "$1.25B", "-$340"
std::string FormatNumber(double v);          // integers plain, otherwise 3 decimals / %.4g
void SetWhy(std::string* why, std::string text);
std::string RegionLabel(uint16_t cvp);       // country name by CVP id ("region #123" if unknown)
std::string RegionLabelIdx(int index);       // by runtime index
std::string DesignLabel(int design);
std::string TechLabel(int tech);

// ---------------------------------------------------------------- validation
bool Need(bool cap, const char* feature, std::string* why);     // capability gate with the standard text
bool GameReady(std::string* why);                               // submit side: readable + in game
bool ApplyReady(std::string& error);                            // apply side
bool Malformed(const wire::Reader& r, std::string& error);      // true (with error) unless fully consumed
// UI side: runtime index valid + active + round-tripping CVP id.
bool RegionOk(int index, uint16_t& cvp, std::string* why, const char* role = "region");
// Apply side: CVP id -> runtime index of an active region (0 + error otherwise).
int RegionFromCvp(uint16_t cvp, std::string& error, const char* role = "region");
uintptr_t RegionPtrFromIdx(int index);                          // game::RegionPtr (0 if empty)
bool HexInMap(int x, int y);                                    // inside the primary map
// Submit helper: sync::Submit(type, payload); on refusal *why = reason.
bool Send(uint16_t type, wire::Writer& w, std::string* why);
// Submit side permission (same decision as Permit, from the local player's point of view).
bool CheckAllowed(uint32_t category, Rule rule, int targetRegion, std::string* why);

// ---------------------------------------------------------------- permission (apply side, 1.3)
// Deterministic: every PC computes the same answer from the command (origin, sourceRegion), the game's
// host id and the replicated policy. A refusal is a normal apply failure ("host only", "not your
// country", "<category> edits are disabled for other players by the host").
bool Permit(const sync::Command& c, Rule rule, uint32_t category, int targetRegion, std::string& error);

// ---------------------------------------------------------------- payload element helpers
// hexes = u16 n (1..kMaxHexesPerEdit), n x (i16 x, i16 y); ids = u16 n (1..kMaxUnitsPerEdit), n x u32.
void WriteHexes(wire::Writer& w, const HexList& hexes);
bool ReadHexes(wire::Reader& r, HexList& out, std::string& error);       // also checks HexInMap
void WriteIds(wire::Writer& w, const UnitIds& ids);
bool ReadIds(wire::Reader& r, UnitIds& out, std::string& error);
bool CheckHexes(const HexList& hexes, std::string* why);                 // submit side: count + bounds
bool CheckIds(const UnitIds& ids, std::string* why);

// ---------------------------------------------------------------- game access helpers (sim thread)
uint64_t  SigOr(const char* name, uint64_t def);   // value / address sig or the default
uintptr_t SigAddr(const char* name);               // resolved sig or 0 (feature must grey out)
uintptr_t WorldAddr();                             // address of the world block (sig "world")

// Game HexRef locator as built on the stack by the game ('cheat annex', rbp-0x21): 0x28 bytes.
struct HexRef {
    uintptr_t map;      // Map*
    uintptr_t cell;     // map[0] + idx*16
    uintptr_t extra;    // map[8] + idx*8
    uintptr_t units;    // map[0x10] + idx*8
    int16_t   x;        // +0x20 (qword at +0x20 = {packed x|y<<16, idx})
    int16_t   y;
    int32_t   idx;      // y*W + x
};
static_assert(sizeof(HexRef) == 0x28);
// Primary map ([world] first qword). x is wrapped when map+0xD8 & 2, y range-checked.
bool HexRefFor(int x, int y, HexRef& out);
inline uint32_t PackHex(int x, int y) { return static_cast<uint32_t>(static_cast<uint16_t>(x)) | (static_cast<uint32_t>(static_cast<uint16_t>(y)) << 16); }

// Units: pointer by id (find_unit_by_id, falling back to the list walk) and the snapshot record.
uintptr_t FindUnitPtr(uint32_t id);
bool      FindUnit(uint32_t id, game::UnitInfo& out);
// New unit / facility id inside an apply (rule 1.1.6): (++*unit_id_counter) | 0x80000000. 0 if unavailable.
uint32_t  NewUnitId();
// Deterministic hash for random effects (rule 1.1.5): never the game's RNGs.
uint64_t  Mix64(uint64_t a, uint64_t b = 0, uint64_t c = 0);
// Hooks / threads
bool OnSimThread();      // the game's sim thread (known after the first slice)
bool InLoadGame();       // a LoadGame call is running

// ---------------------------------------------------------------- SEH-guarded game calls (actions.cpp style)
// Typed: the argument types decide the registers (float / double in xmm, everything else in integer
// registers), so pass exactly the prototype's types. Returns false if fn is 0 or the call faulted.
//   uint64_t r; if (!SafeCall(fn, &r, region, uint8_t(1), int32_t(target))) { error = "the game faulted"; }
template <class R, class... A>
bool SafeCall(uintptr_t fn, R* out, A... args) {
    if (!fn) return false;
    __try {
        const R r = reinterpret_cast<R (*)(A...)>(fn)(args...);
        if (out) *out = r;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
template <class... A>
bool SafeCallVoid(uintptr_t fn, A... args) {
    if (!fn) return false;
    __try {
        reinterpret_cast<void (*)(A...)>(fn)(args...);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// Guarded memory access for raw pointers taken from game structures.
template <class T> bool SafeRead(uintptr_t addr, T& out) {
    if (!addr) return false;
    __try {
        out = *reinterpret_cast<const T*>(addr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
template <class T> bool SafeWrite(uintptr_t addr, const T& v) {
    if (!addr) return false;
    __try {
        *reinterpret_cast<T*>(addr) = v;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
}
