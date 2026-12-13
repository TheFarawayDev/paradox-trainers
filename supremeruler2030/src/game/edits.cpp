// Edits: every game-state change the UI can request, as deterministic sync commands (see edits.h).
//
// Each public function validates its arguments against the live game (UI thread, racy reads are fine),
// serialises a raw wire payload that addresses regions by their stable CVP id, and hands it to
// sync::Submit. The matching apply function runs on the sim thread with the sim lock held (or on the
// UI thread under SimLock while paused in single player), on every PC at the same lockstep point.
// Payloads arrive from the network, so apply re-validates every field from scratch: lengths, counts,
// ranges, CVP ids, field types. Nothing in a payload is ever trusted as an index or pointer.
//
// This file also owns the shared helpers of edits_detail.h, the permission model (FEATURES_SPEC 1.3:
// Allowed on the UI side, Permit on the apply side) and edits::Register, which registers the commands
// below, the ModState commands (mods.cpp) and calls every area registrar (edits_*.cpp).
//
// Payload layouts (little endian, wire::Writer raw mode) - unchanged since 1.0:
//   kSetField     u16 cvp, str field (<=128), i32 element, f64 value
//   kSetProduct   u16 cvp, i32 product, i32 which (0 stock, 1 capacity), f64 value
//   kSetRelation  u16 cvpA, u16 cvpB, i32 kind, f32 value, u8 symmetric
//   kAnnex        u16 conquerorCvp, u16 targetCvp
//   kLiberate     u16 cvp
//   kColonize     u16 masterCvp, u16 targetCvp
//   kPaintHexes   u16 cvp, u32 n (<=4096), n x (i16 x, i16 y)
//   kSpawnUnits   u16 cvp, i32 design, i32 count, i32 x, i32 y, u8 veteran
//   kUnitField    u32 unitId, i32 kind, f32 value
//   kRefillUnits  u16 cvp
//   kCompleteTech u16 cvp, i32 tech
//   kAllTech      u16 cvp
// Permission rules (apply side, multiplayer only; the host may do everything):
//   Own: kSetField kSetProduct (Countries), kSetRelation (Diplomacy, side A), kSpawnUnits kRefillUnits
//        kUnitField (Military, unit owner), kCompleteTech kAllTech (Technology)
//   Host: kAnnex kLiberate kColonize (Countries), kPaintHexes (Map)
#include "game/edits.h"
#include "game/edits_detail.h"
#include "game/permission.h"
#include "game/game.h"
#include "game/game_detail.h"
#include "game/hooks_ext.h"
#include "game/mods.h"
#include "net/sync.h"
#include "net/wire.h"
#include "core/core.h"

#include <windows.h>

#include <atomic>
#include <cfloat>
#include <cstdarg>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <limits>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

// Area registrars that are not linked (their work package has not landed yet) resolve to
// DefaultRegistrar, so the DLL always links. MSVC x64 names of void sc::edits::detail::F(void).
#pragma comment(linker, "/alternatename:?RegisterCheatCommands@detail@edits@sc@@YAXXZ=?DefaultRegistrar@detail@edits@sc@@YAXXZ")
#pragma comment(linker, "/alternatename:?RegisterCountryCommands@detail@edits@sc@@YAXXZ=?DefaultRegistrar@detail@edits@sc@@YAXXZ")
#pragma comment(linker, "/alternatename:?RegisterGovernmentCommands@detail@edits@sc@@YAXXZ=?DefaultRegistrar@detail@edits@sc@@YAXXZ")
#pragma comment(linker, "/alternatename:?RegisterDiplomacyCommands@detail@edits@sc@@YAXXZ=?DefaultRegistrar@detail@edits@sc@@YAXXZ")
#pragma comment(linker, "/alternatename:?RegisterUnitCommands@detail@edits@sc@@YAXXZ=?DefaultRegistrar@detail@edits@sc@@YAXXZ")
#pragma comment(linker, "/alternatename:?RegisterMapCommands@detail@edits@sc@@YAXXZ=?DefaultRegistrar@detail@edits@sc@@YAXXZ")
#pragma comment(linker, "/alternatename:?RegisterTechCommands@detail@edits@sc@@YAXXZ=?DefaultRegistrar@detail@edits@sc@@YAXXZ")

namespace sc::edits {

// ================================================================ shared helpers (edits_detail.h)
namespace detail {

void DefaultRegistrar() {
    SC_DEBUG("edits", "an area registrar is not linked in this build (feature package missing)");
}

namespace {
std::mutex g_shutdownMu;
std::vector<void (*)()> g_shutdownHooks;
}

void AddShutdownHook(void (*fn)()) {
    if (!fn) return;
    std::lock_guard<std::mutex> lk(g_shutdownMu);
    g_shutdownHooks.push_back(fn);
}

// ---------------------------------------------------------------- formatting (no ui dependency)
std::string Printf(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    return buf;
}

std::string FormatMoney(double v) {
    if (!std::isfinite(v)) return "$?";
    const char* sign = v < 0 ? "-" : "";
    const double a = std::fabs(v);
    if (a >= 1e12) return Printf("%s$%.2fT", sign, a / 1e12);
    if (a >= 1e9)  return Printf("%s$%.2fB", sign, a / 1e9);
    if (a >= 1e6)  return Printf("%s$%.2fM", sign, a / 1e6);
    if (a >= 1e4)  return Printf("%s$%.1fK", sign, a / 1e3);
    return Printf("%s$%.0f", sign, a);
}

std::string FormatNumber(double v) {
    if (!std::isfinite(v)) return "?";
    if (std::fabs(v) < 1e15 && v == std::floor(v)) return Printf("%.0f", v);
    const double a = std::fabs(v);
    if (a >= 1e6 || a < 1e-3) return Printf("%.4g", v);
    return Printf("%.3f", v);
}

void SetWhy(std::string* why, std::string text) {
    if (why) *why = std::move(text);
}

std::string RegionLabel(uint16_t cvp) {
    const int idx = game::RegionIndexFromCvp(cvp);
    if (idx > 0 && idx <= game::RegionMaxIndex()) {
        std::string n = game::RegionName(idx);
        if (!n.empty()) return n;
    }
    return "region #" + std::to_string(cvp);
}

std::string RegionLabelIdx(int index) {
    if (index > 0 && index <= game::RegionMaxIndex()) {
        std::string n = game::RegionName(index);
        if (!n.empty()) return n;
    }
    return "region " + std::to_string(index);
}

std::string DesignLabel(int design) {
    std::string n = (design > 0 && design <= game::DesignMaxId()) ? game::DesignName(design) : std::string();
    return n.empty() ? "design #" + std::to_string(design) : n;
}

std::string TechLabel(int tech) {
    std::string n = (tech >= 0 && tech < game::TechCount()) ? game::TechName(tech) : std::string();
    return n.empty() ? "tech #" + std::to_string(tech) : n;
}

// ---------------------------------------------------------------- shared validation
bool Need(bool cap, const char* feature, std::string* why) {
    if (cap) return true;
    SetWhy(why, std::string(feature) + " is unavailable (signatures did not resolve for this game build)");
    return false;
}

bool GameReady(std::string* why) {
    if (!game::Caps().read) { SetWhy(why, "game memory is not readable (core signatures missing)"); return false; }
    if (!game::InGame()) { SetWhy(why, "no game is running"); return false; }
    return true;
}

// Region given by runtime index (UI side): valid, active and addressable by a round-tripping CVP id.
bool RegionOk(int index, uint16_t& cvp, std::string* why, const char* role) {
    if (index <= 0 || index > game::RegionMaxIndex()) {
        SetWhy(why, Printf("invalid %s index %d", role, index));
        return false;
    }
    if (!game::RegionActive(index)) {
        SetWhy(why, Printf("%s %s is not active", role, game::RegionName(index).c_str()));
        return false;
    }
    cvp = game::RegionCvpId(index);
    if (cvp == 0 || game::RegionIndexFromCvp(cvp) != index) {
        SetWhy(why, Printf("%s %d has no stable CVP id", role, index));
        return false;
    }
    return true;
}

// Region given by CVP id (apply side, payload from the network).
int RegionFromCvp(uint16_t cvp, std::string& error, const char* role) {
    if (cvp == 0) { error = Printf("%s CVP id 0 is invalid", role); return 0; }
    const int idx = game::RegionIndexFromCvp(cvp);
    if (idx <= 0 || idx > game::RegionMaxIndex()) { error = Printf("%s CVP %u does not exist", role, (unsigned)cvp); return 0; }
    if (!game::RegionActive(idx)) { error = Printf("%s %s is not active", role, RegionLabel(cvp).c_str()); return 0; }
    return idx;
}

uintptr_t RegionPtrFromIdx(int index) { return game::RegionPtr(index); }

bool ApplyReady(std::string& error) {
    if (!game::Caps().read) { error = "game memory is not readable"; return false; }
    if (!game::InGame()) { error = "no game is running"; return false; }
    return true;
}

bool Malformed(const wire::Reader& r, std::string& error) {
    if (r.done()) return false;
    error = "malformed payload";
    return true;
}

bool Send(uint16_t type, wire::Writer& w, std::string* why) {
    std::string reason;
    if (!sync::Submit(type, std::move(w.raw()), &reason)) {
        SetWhy(why, reason.empty() ? "the sync engine refused the edit" : reason);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- permission (FEATURES_SPEC 1.3)
bool CheckAllowed(uint32_t category, Rule rule, int targetRegion, std::string* why) {
    return Allowed(category, rule, targetRegion, why);
}

bool Permit(const sync::Command& c, Rule rule, uint32_t category, int targetRegion, std::string& error) {
    if (rule == Rule::Local) return true;
    perm::Actor who;
    who.multiplayer = game::IsMultiplayer();                  // single player: everything is allowed
    if (!who.multiplayer) return true;
    const uint64_t host = game::HostSteamId();                // session +0x2E8: identical on every PC
    who.privileged = c.origin != 0 && host != 0 && c.origin == host;
    who.region = static_cast<int>(c.sourceRegion);
    // The policy is replicated: identical on every PC, so every PC reaches the same verdict.
    switch (perm::Decide(rule, category, targetRegion, who, mods::State().global.policy)) {
    case perm::Verdict::Allow: return true;
    case perm::Verdict::HostOnly: error = "host only"; return false;
    case perm::Verdict::CategoryOff:
        error = Printf("%s edits are disabled for other players by the host", CategoryName(category));
        return false;
    case perm::Verdict::NotYourCountry: error = "not your country"; return false;
    }
    return false;
}

// ---------------------------------------------------------------- payload element helpers
void WriteHexes(wire::Writer& w, const HexList& hexes) {
    w.u16(static_cast<uint16_t>(hexes.size()));
    for (const auto& [x, y] : hexes) w.pod(x).pod(y);
}

bool ReadHexes(wire::Reader& r, HexList& out, std::string& error) {
    out.clear();
    const uint16_t n = r.u16();
    if (!r.ok() || n == 0 || n > kMaxHexesPerEdit || r.remaining() < static_cast<size_t>(n) * 4) {
        error = "malformed hex list";
        return false;
    }
    out.reserve(n);
    for (uint16_t i = 0; i < n; ++i) {
        int16_t x = 0, y = 0;
        r.pod(x);
        r.pod(y);
        if (!HexInMap(x, y)) { error = Printf("hex (%d, %d) is outside the map", x, y); return false; }
        out.emplace_back(x, y);
    }
    return r.ok();
}

void WriteIds(wire::Writer& w, const UnitIds& ids) {
    w.u16(static_cast<uint16_t>(ids.size()));
    for (uint32_t id : ids) w.u32(id);
}

bool ReadIds(wire::Reader& r, UnitIds& out, std::string& error) {
    out.clear();
    const uint16_t n = r.u16();
    if (!r.ok() || n == 0 || n > kMaxUnitsPerEdit || r.remaining() < static_cast<size_t>(n) * 4) {
        error = "malformed unit list";
        return false;
    }
    out.reserve(n);
    for (uint16_t i = 0; i < n; ++i) {
        const uint32_t id = r.u32();
        if (id == 0) { error = "invalid unit id 0"; return false; }
        out.push_back(id);
    }
    return r.ok();
}

bool CheckHexes(const HexList& hexes, std::string* why) {
    if (hexes.empty()) { SetWhy(why, "no hexes selected"); return false; }
    if (hexes.size() > kMaxHexesPerEdit) { SetWhy(why, Printf("at most %zu hexes per edit", kMaxHexesPerEdit)); return false; }
    for (const auto& [x, y] : hexes)
        if (!HexInMap(x, y)) { SetWhy(why, Printf("hex (%d, %d) is outside the map", x, y)); return false; }
    return true;
}

bool CheckIds(const UnitIds& ids, std::string* why) {
    if (ids.empty()) { SetWhy(why, "no units selected"); return false; }
    if (ids.size() > kMaxUnitsPerEdit) { SetWhy(why, Printf("at most %zu units per edit", kMaxUnitsPerEdit)); return false; }
    for (uint32_t id : ids)
        if (id == 0) { SetWhy(why, "invalid unit id 0"); return false; }
    return true;
}

// ---------------------------------------------------------------- game access helpers
uint64_t SigOr(const char* name, uint64_t def) {
    return sigs::Ok(name) ? sigs::Get(name) : def;
}

uintptr_t SigAddr(const char* name) {
    return sigs::Ok(name) ? static_cast<uintptr_t>(sigs::Get(name)) : 0;
}

uintptr_t WorldAddr() { return game::detail::g.world; }

namespace {
struct PrimaryMap { uintptr_t map, cells, extra, units; int width, height; bool wrap; };
bool LoadPrimaryMap(PrimaryMap& m) {
    using namespace game::detail;
    m = PrimaryMap{};
    m.map = Ptr(g.world);                     // [world] first qword = primary Map*
    if (!m.map) return false;
    m.cells = Ptr(m.map + g.off.mapCells);
    m.extra = Ptr(m.map + g.off.mapExtra);
    m.units = Ptr(m.map + g.off.mapUnits);
    m.width = Rd<int32_t>(m.map + g.off.mapWidth, 0);
    m.height = Rd<int32_t>(m.map + g.off.mapHeight, 0);
    m.wrap = (Rd<uint32_t>(m.map + g.off.mapFlags, 0) & 2u) != 0;
    return m.cells && m.extra && m.units && m.width > 0 && m.height > 0 && m.width <= 100000 && m.height <= 100000;
}
}

bool HexInMap(int x, int y) {
    PrimaryMap m;
    if (!LoadPrimaryMap(m)) return false;
    return x >= 0 && y >= 0 && x < m.width && y < m.height;
}

bool HexRefFor(int x, int y, HexRef& out) {
    using namespace game::detail;
    out = HexRef{};
    PrimaryMap m;
    if (!LoadPrimaryMap(m)) return false;
    if (y < 0 || y >= m.height) return false;
    if (m.wrap) x = ((x % m.width) + m.width) % m.width;
    else if (x < 0 || x >= m.width) return false;
    const int idx = y * m.width + x;
    out.map = m.map;
    out.cell = m.cells + static_cast<uint64_t>(idx) * g.off.cellStride;
    out.extra = m.extra + static_cast<uint64_t>(idx) * 8;
    out.units = m.units + static_cast<uint64_t>(idx) * 8;
    out.x = static_cast<int16_t>(x);
    out.y = static_cast<int16_t>(y);
    out.idx = idx;
    return true;
}

uintptr_t FindUnitPtr(uint32_t id) {
    if (id == 0) return 0;
    // FindUnitById(rcx unused, edx id) -> Unit* (takes unit_list_lock itself; NULL if missing / dead).
    if (const uintptr_t fn = SigAddr("find_unit_by_id")) {
        uint64_t r = 0;
        if (SafeCall(fn, &r, uint64_t{0}, id)) return static_cast<uintptr_t>(r);
    }
    game::UnitInfo u{};
    return FindUnit(id, u) ? u.ptr : 0;
}

bool FindUnit(uint32_t id, game::UnitInfo& out) {
    bool found = false;
    game::ForEachUnit([&](const game::UnitInfo& u) {
        if (u.id != id) return true;
        out = u;
        found = true;
        return false;
    });
    return found;
}

uint32_t NewUnitId() {
    const uintptr_t counter = game::detail::g.unitIdCounter;
    if (!counter) return 0;
    uint32_t v = 0;
    if (!SafeRead(counter, v)) return 0;
    ++v;
    if (!SafeWrite(counter, v)) return 0;
    return v | 0x80000000u;
}

uint64_t Mix64(uint64_t a, uint64_t b, uint64_t c) {
    auto mix = [](uint64_t z) {   // splitmix64 finaliser
        z += 0x9E3779B97F4A7C15ull;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    };
    return mix(mix(mix(a) ^ b) ^ c);
}

bool OnSimThread() { return game::detail::OnSimThread(); }
bool InLoadGame() { return game::ext::InLoadGame(); }

} // namespace detail

// ================================================================ permission model (UI side)
const char* CategoryName(uint32_t category) {
    switch (category) {
    case kCatCountries: return "Country";
    case kCatGovernment: return "Government";
    case kCatDiplomacy: return "Diplomacy";
    case kCatMilitary: return "Military";
    case kCatMap: return "Map";
    case kCatTechnology: return "Technology";
    case kCatCheats: return "Cheat";
    case kCatModifiers: return "Modifier";
    default: return "These";
    }
}

bool Allowed(uint32_t category, Rule rule, int targetRegion, std::string* why) {
    if (rule == Rule::Local) return true;
    perm::Actor who;
    who.multiplayer = game::IsMultiplayer();
    if (!who.multiplayer) return true;
    who.privileged = game::IsHost();
    who.region = who.privileged ? 0 : game::PlayerRegion();
    switch (perm::Decide(rule, category, targetRegion, who, mods::CurrentPolicy())) {
    case perm::Verdict::Allow: return true;
    case perm::Verdict::HostOnly: detail::SetWhy(why, "Host only in multiplayer"); return false;
    case perm::Verdict::CategoryOff:
        detail::SetWhy(why, detail::Printf("The host has not allowed %s edits for other players", CategoryName(category)));
        return false;
    case perm::Verdict::NotYourCountry: detail::SetWhy(why, "Only for your own country"); return false;
    }
    return false;
}

namespace {
using namespace detail;

constexpr const char* kLog = "edits";

constexpr size_t   kMaxFieldName  = 128;
constexpr uint32_t kMaxPaintHexes = 4096;
constexpr int      kMaxSpawnCount = 200;
constexpr uint64_t kRegionSize    = 0x1BDD8;   // CRegion allocation size (ctor 0x693A70)
// CRegion header: +0 state, +4 u16 runtime index, +8 u16 CVP id. Never editable through SetField.
constexpr uint64_t kRegionHeaderProtected = 0x0A;
// +0x8C u16 master/colonizer RUNTIME index (RE_NOTES "country" header): the game indexes Region*[1024]
// with it unchecked, so a bad value would crash every PC. Changed only through Colonize/Liberate.
constexpr uint64_t kRegionMasterOff = 0x8C, kRegionMasterLen = 2;

bool IsMoneyField(std::string_view name) {
    // treasury, total GDP and GDP per capita are shown as money; everything else as a plain number.
    return name.find("treasury") != std::string_view::npos || name == "gdp" || name == "gdpc";
}

const char* RelationKindName(int kind) {
    switch (kind) {
    case 0: return "diplomatic relation";
    case 1: return "civilian relation";
    case 2: return "war justification";
    default: return "relation";
    }
}

const char* UnitFieldName(int kind) {
    switch (kind) {
    case 0: return "strength";
    case 1: return "fuel";
    case 2: return "supply";
    case 3: return "efficiency";
    case 4: return "experience";
    case 5: return "morale";
    default: return "field";
    }
}

// ---------------------------------------------------------------- field checks
size_t FieldElemSize(int type) {
    switch (type) {
    case 1: case 2: case 3: return 4;
    case 5: case 9:         return 1;
    case 6: case 7:         return 2;
    case 8:                 return 4;   // bit inside (at most) a dword
    case 10:                return 8;
    default:                return 0;
    }
}

bool FieldTypeEditable(int type) {
    switch (type) {
    case 1: case 2: case 3: case 5: case 6: case 7: case 8: case 9: case 10: return true;
    default: return false;   // 4 = char*, 0 = terminator, unknown
    }
}

// Exactly the ranges game::WriteFieldRaw stores without clamping (fields.cpp: 1 int32, 2 uint32,
// 5 uint8, 9 int8, 6 int16, 7 uint16; integers are rounded). Anything outside is refused rather than
// silently clamped, so the event log never shows a value that differs from what was written.
bool ValueFitsType(int type, double v) {
    if (!std::isfinite(v)) return false;
    const double r = std::round(v);
    switch (type) {
    case 1:  return r >= (double)INT32_MIN && r <= (double)INT32_MAX;
    case 2:  return r >= 0.0 && r <= (double)UINT32_MAX;
    case 3:  return std::fabs(v) <= 3.4e38;
    case 5:  return r >= 0.0 && r <= 255.0;
    case 9:  return r >= -128.0 && r <= 127.0;
    case 6:  return r >= -32768.0 && r <= 32767.0;
    case 7:  return r >= 0.0 && r <= 65535.0;
    case 8:  return true;    // bit: value != 0 sets it
    case 10: return true;
    default: return false;
    }
}

bool IsIntegerType(int type) {
    switch (type) {
    case 1: case 2: case 5: case 6: case 7: case 9: return true;
    default: return false;
    }
}

bool Overlaps(uint64_t a, uint64_t alen, uint64_t b, uint64_t blen) { return a < b + blen && b < a + alen; }

// Shared by submit and apply: field exists in CVP, editable type, element in range, value fits, and
// the field does not overlap the region header (state / runtime index / CVP id).
const game::Field* CheckField(std::string_view name, int element, double value, std::string& error) {
    if (name.empty() || name.size() > kMaxFieldName) { error = "invalid field name"; return nullptr; }
    const game::Field* f = game::FindField("CVP", name);
    if (!f) { error = "unknown CVP field '" + std::string(name) + "'"; return nullptr; }
    if (!FieldTypeEditable(f->type)) {
        error = "field '" + f->name + "' is not numeric (" + game::FieldTypeName(f->type) + ")";
        return nullptr;
    }
    const uint32_t count = f->count < 1 ? 1u : f->count;
    if (element < 0 || (uint32_t)element >= count) {
        error = Printf("element %d out of range for '%s' (count %u)", element, f->name.c_str(), count);
        return nullptr;
    }
    const size_t es = FieldElemSize(f->type);
    const uint64_t span = f->type == 8 ? es : es * count;
    if (f->offset < kRegionHeaderProtected || f->offset + span > kRegionSize) {
        error = "field '" + f->name + "' lies outside the editable region record";
        return nullptr;
    }
    // Bytes actually written by this element (type 8: read-modify-write of at most a dword).
    const uint64_t wOff = f->type == 8 ? f->offset : f->offset + (uint64_t)element * es;
    if (Overlaps(wOff, es, kRegionMasterOff, kRegionMasterLen)) {
        error = "field '" + f->name + "' overlaps the master region index (use Colonize / Liberate)";
        return nullptr;
    }
    if (f->type == 8) {
        if (f->mask == 0 || element >= 32 || ((uint64_t)f->mask << element) > 0xFFFFFFFFull) {
            error = "bit field '" + f->name + "' has an unusable mask";
            return nullptr;
        }
    }
    if (!ValueFitsType(f->type, value)) {
        error = "value " + FormatNumber(value) + " does not fit field '" + f->name + "' (" + game::FieldTypeName(f->type) + ")";
        return nullptr;
    }
    return f;
}

// Type 8: set/clear (mask << element) in the smallest integer that holds the shifted mask, so no
// neighbouring byte is rewritten. Sim thread / under the sim lock only.
bool WriteBitField(uintptr_t record, const game::Field& f, int element, bool on) {
    const uint64_t m = (uint64_t)f.mask << element;
    const uintptr_t at = record + (uintptr_t)f.offset;
    if (m <= 0xFFu) {
        uint8_t v; if (!mem::Read(at, v)) return false;
        v = on ? (uint8_t)(v | m) : (uint8_t)(v & ~m);
        return mem::Write(at, v);
    }
    if (m <= 0xFFFFu) {
        uint16_t v; if (!mem::Read(at, v)) return false;
        v = on ? (uint16_t)(v | m) : (uint16_t)(v & ~m);
        return mem::Write(at, v);
    }
    uint32_t v; if (!mem::Read(at, v)) return false;
    v = on ? (uint32_t)(v | m) : (uint32_t)(v & ~(uint32_t)m);
    return mem::Write(at, v);
}

// Product sub-record: region + off_product_block + p * product_stride; stock +0, capacity +0xC
// (debug string 'stock/capacity/demand' reads +0x14DA4/+0x14DB0/+0x14DB4, high confidence).
uintptr_t ProductValueAddr(uintptr_t region, int product, int which) {
    const uint64_t block  = SigOr("off_product_block", 0x14DA4);
    const uint64_t stride = SigOr("product_stride", 0x150);
    const uint64_t capOff = SigOr("product_off_capacity", 0xC);
    const uint64_t off = block + (uint64_t)product * stride + (which == 0 ? 0 : capOff);
    if (stride < 0x10 || off + sizeof(float) > kRegionSize) return 0;
    return region + (uintptr_t)off;
}

bool ProductInRange(int product) {
    const int n = game::ProductCount();
    return product >= 0 && product < n && product < 12;   // the CRegion holds 12 product blocks
}

// The existing commands validate hexes against the ACTIVE map (game::Map), as in 1.0.
bool HexInActiveMap(int x, int y) {
    const game::MapInfo m = game::Map();
    return m.cells != 0 && x >= 0 && y >= 0 && x < m.width && y < m.height;
}

bool UnitValueOk(int kind, float value, const game::UnitInfo* u, std::string& error) {
    if (!std::isfinite(value) || value < 0.0f) { error = "unit values must be finite and >= 0"; return false; }
    float maxv = 0;
    switch (kind) {
    case 0: maxv = (u && u->maxStrength > 0) ? u->maxStrength : 1e6f; break;
    case 1: case 2: maxv = 1e9f; break;
    case 3: maxv = 1.2f; break;     // UI maximum (veteran spawns use 1.2)
    case 4: maxv = 5.0f; break;     // scale uncertain (0..1 in the UI, veteran spawn writes 5.0): permissive cap
    case 5: maxv = 1.0f; break;
    default: error = Printf("invalid unit field kind %d", kind); return false;
    }
    if (value > maxv) { error = Printf("%s must be <= %s", UnitFieldName(kind), FormatNumber(maxv).c_str()); return false; }
    return true;
}


// ================================================================ apply / describe
// -------- kSetField
bool ApplySetField(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const std::string name = r.str(kMaxFieldName);
    const int32_t element = r.i32();
    const double value = r.f64();
    if (Malformed(r, error)) return false;
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatCountries, idx, error)) return false;
    const game::Field* f = CheckField(name, element, value, error);
    if (!f) return false;
    const uintptr_t rec = game::RegionPtr(idx);
    if (!rec) { error = "region record missing"; return false; }
    const bool ok = f->type == 8 ? WriteBitField(rec, *f, element, value != 0.0)
                                 : game::WriteFieldRaw(rec, *f, element, value);
    if (!ok) { error = "write to '" + f->name + "' failed"; return false; }
    return true;
}

std::string DescribeSetField(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const std::string name = r.str(kMaxFieldName);
    const int32_t element = r.i32();
    const double value = r.f64();
    if (!r.done()) return "Set field (malformed)";
    const game::Field* f = game::FindField("CVP", name);
    const std::string shown = f ? f->name : name;
    std::string label = shown;
    if (f && f->count > 1) label += "[" + std::to_string(element) + "]";
    const std::string who = RegionLabel(cvp);
    if (f && f->type == 8)
        return "Turned " + std::string(value != 0.0 ? "on " : "off ") + label + " for " + who;
    const std::string v = IsMoneyField(shown) ? FormatMoney(value) : FormatNumber(value);
    return "Set " + label + " of " + who + " to " + v;
}

// -------- kSetProduct
bool ApplySetProduct(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const int32_t product = r.i32();
    const int32_t which = r.i32();
    const double value = r.f64();
    if (Malformed(r, error)) return false;
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatCountries, idx, error)) return false;
    if (!ProductInRange(product)) { error = Printf("product %d out of range", product); return false; }
    if (which != 0 && which != 1) { error = Printf("invalid product value kind %d", which); return false; }
    if (!std::isfinite(value) || value < 0.0 || value > 1e12) { error = "product value out of range"; return false; }
    const uintptr_t rec = game::RegionPtr(idx);
    if (!rec) { error = "region record missing"; return false; }
    const uintptr_t at = ProductValueAddr(rec, product, which);
    if (!at || !mem::Write(at, (float)value)) { error = "product write failed"; return false; }
    return true;
}

std::string DescribeSetProduct(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const int32_t product = r.i32();
    const int32_t which = r.i32();
    const double value = r.f64();
    if (!r.done()) return "Set product (malformed)";
    std::string pn = ProductInRange(product) ? game::ProductName(product) : std::string();
    if (pn.empty()) pn = "product " + std::to_string(product);
    return Printf("Set %s %s of %s to %s", pn.c_str(), which == 0 ? "stock" : "capacity",
                  RegionLabel(cvp).c_str(), FormatNumber(value).c_str());
}

// -------- kSetRelation
bool RelationValueOk(float v) { return std::isfinite(v) && std::fabs(v) <= 1e6f; }

bool ApplySetRelation(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t ca = r.u16();
    const uint16_t cb = r.u16();
    const int32_t kind = r.i32();
    const float value = r.f32();
    const uint8_t sym = r.u8();
    if (Malformed(r, error)) return false;
    const int a = RegionFromCvp(ca, error, "first region");
    if (!a) return false;
    const int b = RegionFromCvp(cb, error, "second region");
    if (!b) return false;
    if (!Permit(c, Rule::Own, kCatDiplomacy, a, error)) return false;
    if (a == b) { error = "a region has no relation with itself"; return false; }
    if (kind < 0 || kind > 2) { error = Printf("invalid relation kind %d", kind); return false; }
    if (!RelationValueOk(value)) { error = "relation value out of range"; return false; }
    if (!game::act::SetRelation(a, b, kind, value, sym != 0)) { error = "the game refused the relation change"; return false; }
    return true;
}

std::string DescribeSetRelation(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t ca = r.u16();
    const uint16_t cb = r.u16();
    const int32_t kind = r.i32();
    const float value = r.f32();
    const uint8_t sym = r.u8();
    if (!r.done()) return "Set relation (malformed)";
    return Printf("Set %s of %s %s %s to %s", RelationKindName(kind), RegionLabel(ca).c_str(),
                  sym ? "and" : "towards", RegionLabel(cb).c_str(), FormatNumber(value).c_str());
}

// -------- kAnnex
bool ApplyAnnex(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cc = r.u16();
    const uint16_t ct = r.u16();
    if (Malformed(r, error)) return false;
    if (!game::Caps().actions || !game::Caps().map) { error = "annex is unavailable on this PC"; return false; }
    const int conq = RegionFromCvp(cc, error, "conqueror");
    if (!conq) return false;
    const int target = RegionFromCvp(ct, error, "target");
    if (!target) return false;
    if (!Permit(c, Rule::Host, kCatCountries, conq, error)) return false;
    if (conq == target) { error = "a region cannot annex itself"; return false; }
    const bool ok = game::act::AnnexRegion(conq, target);
    // Bulk hex ownership change: rebuild the derived world state (game.h: Recalculate after bulk edits).
    game::act::Recalculate();
    if (!ok) { error = "the game refused the annexation"; return false; }
    return true;
}

std::string DescribeAnnex(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cc = r.u16();
    const uint16_t ct = r.u16();
    if (!r.done()) return "Annex (malformed)";
    return "Annexed " + RegionLabel(ct) + " into " + RegionLabel(cc);
}

// -------- kLiberate
bool ApplyLiberate(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    if (Malformed(r, error)) return false;
    if (!game::Caps().actions) { error = "liberate is unavailable on this PC"; return false; }
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Host, kCatCountries, idx, error)) return false;
    // func_766B40 takes the region's current master as an argument (medium confidence): only call it
    // for regions that actually have one.
    if (game::RegionMaster(idx) == 0) { error = RegionLabel(cvp) + " is already independent"; return false; }
    const bool ok = game::act::Liberate(idx);
    game::act::Recalculate();
    if (!ok) { error = "the game refused the liberation"; return false; }
    return true;
}

std::string DescribeLiberate(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    if (!r.done()) return "Liberate (malformed)";
    return "Liberated " + RegionLabel(cvp);
}

// -------- kColonize
bool ApplyColonize(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cm = r.u16();
    const uint16_t ct = r.u16();
    if (Malformed(r, error)) return false;
    if (!game::Caps().actions) { error = "colonize is unavailable on this PC"; return false; }
    const int master = RegionFromCvp(cm, error, "master");
    if (!master) return false;
    const int target = RegionFromCvp(ct, error, "target");
    if (!target) return false;
    if (!Permit(c, Rule::Host, kCatCountries, master, error)) return false;
    if (master == target) { error = "a region cannot colonize itself"; return false; }
    if (game::RegionMaster(target) == master) { error = RegionLabel(ct) + " is already a colony of " + RegionLabel(cm); return false; }
    if (game::RegionMaster(master) == target) { error = "cannot colonize your own master"; return false; }
    const bool ok = game::act::Colonize(master, target);
    game::act::Recalculate();
    if (!ok) { error = "the game refused the colonization"; return false; }
    return true;
}

std::string DescribeColonize(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cm = r.u16();
    const uint16_t ct = r.u16();
    if (!r.done()) return "Colonize (malformed)";
    return "Made " + RegionLabel(ct) + " a colony of " + RegionLabel(cm);
}

// -------- kPaintHexes
bool ApplyPaintHexes(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint32_t n = r.u32();
    if (!r.ok() || n == 0 || n > kMaxPaintHexes || r.remaining() != (size_t)n * 4) { error = "malformed payload"; return false; }
    if (!game::Caps().map) { error = "map painting is unavailable on this PC"; return false; }
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Host, kCatMap, idx, error)) return false;
    std::vector<std::pair<int, int>> hexes;
    hexes.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        int16_t x = 0, y = 0;
        r.pod(x);
        r.pod(y);
        if (!HexInActiveMap(x, y)) { error = Printf("hex (%d, %d) is outside the map", x, y); return false; }
        hexes.emplace_back(x, y);
    }
    if (Malformed(r, error)) return false;
    uint32_t failed = 0, changed = 0;
    for (const auto& [x, y] : hexes) {
        if (game::HexOwner(x, y) == idx) continue;   // identical state on every PC -> identical skips
        if (game::act::SetHexOwner(x, y, idx)) ++changed;
        else ++failed;
    }
    if (changed) game::act::Recalculate();
    if (failed) { error = Printf("%u of %u hexes could not be painted", failed, n); return false; }
    return true;
}

std::string DescribePaintHexes(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const uint32_t n = r.u32();
    if (!r.ok() || n > kMaxPaintHexes || r.remaining() != (size_t)n * 4) return "Paint hexes (malformed)";
    if (n == 1) {
        int16_t x = 0, y = 0;
        r.pod(x);
        r.pod(y);
        return Printf("Gave hex (%d, %d) to %s", x, y, RegionLabel(cvp).c_str());
    }
    return Printf("Gave %u hexes to %s", n, RegionLabel(cvp).c_str());
}

// -------- kSpawnUnits
bool ApplySpawnUnits(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const int32_t design = r.i32();
    const int32_t count = r.i32();
    const int32_t x = r.i32();
    const int32_t y = r.i32();
    const uint8_t veteran = r.u8();
    if (Malformed(r, error)) return false;
    if (!game::Caps().units || !game::Caps().actions) { error = "unit spawning is unavailable on this PC"; return false; }
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatMilitary, idx, error)) return false;
    if (!game::DesignValid(design)) { error = Printf("unit design %d is not valid", design); return false; }
    if (count < 1 || count > kMaxSpawnCount) { error = Printf("count must be 1..%d", kMaxSpawnCount); return false; }
    if (!HexInActiveMap(x, y)) { error = Printf("hex (%d, %d) is outside the map", x, y); return false; }
    // SpawnUnits draws ids from the shared unit-id counter; every PC runs this at the same point, so
    // the new ids match everywhere.
    if (!game::act::SpawnUnits(idx, design, count, x, y, veteran != 0)) { error = "the game refused to spawn the units"; return false; }
    return true;
}

std::string DescribeSpawnUnits(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const int32_t design = r.i32();
    const int32_t count = r.i32();
    const int32_t x = r.i32();
    const int32_t y = r.i32();
    const uint8_t veteran = r.u8();
    if (!r.done()) return "Spawn units (malformed)";
    return Printf("Spawned %d x %s%s for %s at (%d, %d)", count, veteran ? "veteran " : "",
                  DesignLabel(design).c_str(), RegionLabel(cvp).c_str(), x, y);
}

// -------- kUnitField
bool ApplyUnitField(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint32_t id = r.u32();
    const int32_t kind = r.i32();
    const float value = r.f32();
    if (Malformed(r, error)) return false;
    if (!game::Caps().units) { error = "unit edits are unavailable on this PC"; return false; }
    if (id == 0) { error = "invalid unit id"; return false; }
    game::UnitInfo u{};
    if (!FindUnit(id, u)) { error = Printf("unit #%u no longer exists", id); return false; }
    if (!Permit(c, Rule::Own, kCatMilitary, u.owner, error)) return false;
    if (!UnitValueOk(kind, value, &u, error)) return false;
    if (!game::act::SetUnitField(id, kind, value)) { error = "the unit write failed"; return false; }
    return true;
}

std::string DescribeUnitField(const sync::Command& c) {
    // Deliberately lock-free: no unit-list walk here (describe may run with the sync mutex held).
    wire::Reader r(c.payload);
    const uint32_t id = r.u32();
    const int32_t kind = r.i32();
    const float value = r.f32();
    if (!r.done()) return "Unit edit (malformed)";
    return Printf("Set %s of unit #%u to %s", UnitFieldName(kind), id, FormatNumber(value).c_str());
}

// -------- kRefillUnits
bool ApplyRefillUnits(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    if (Malformed(r, error)) return false;
    if (!game::Caps().units) { error = "unit edits are unavailable on this PC"; return false; }
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatMilitary, idx, error)) return false;
    if (!game::act::RefillUnits(idx)) { error = "refill failed"; return false; }
    return true;
}

std::string DescribeRefillUnits(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    if (!r.done()) return "Refill units (malformed)";
    return "Refilled all units of " + RegionLabel(cvp);
}

// -------- kCompleteTech
bool ApplyCompleteTech(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const int32_t tech = r.i32();
    if (Malformed(r, error)) return false;
    if (!game::Caps().tech) { error = "technology edits are unavailable on this PC"; return false; }
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatTechnology, idx, error)) return false;
    if (tech < 0 || tech >= game::TechCount()) { error = Printf("tech %d out of range", tech); return false; }
    if (game::TechKnown(idx, tech)) return true;   // already researched: deterministic no-op
    // act::CompleteTech sets the known bit / node flag and already runs World::Recalc(-1) itself.
    if (!game::act::CompleteTech(idx, tech)) { error = "the game refused the research"; return false; }
    return true;
}

std::string DescribeCompleteTech(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    const int32_t tech = r.i32();
    if (!r.done()) return "Complete tech (malformed)";
    return "Researched " + TechLabel(tech) + " for " + RegionLabel(cvp);
}

// -------- kAllTech
bool ApplyAllTech(const sync::Command& c, std::string& error) {
    if (!ApplyReady(error)) return false;
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    if (Malformed(r, error)) return false;
    if (!game::Caps().tech) { error = "technology edits are unavailable on this PC"; return false; }
    const int idx = RegionFromCvp(cvp, error);
    if (!idx) return false;
    if (!Permit(c, Rule::Own, kCatTechnology, idx, error)) return false;
    // act::CompleteAllTech runs World::Recalc(-1) once after the loop.
    if (!game::act::CompleteAllTech(idx)) { error = "the game refused the research"; return false; }
    return true;
}

std::string DescribeAllTech(const sync::Command& c) {
    wire::Reader r(c.payload);
    const uint16_t cvp = r.u16();
    if (!r.done()) return "Complete all tech (malformed)";
    return "Researched every technology for " + RegionLabel(cvp);
}

} // namespace

// ================================================================ registration
void Register() {
    static bool done = false;
    if (done) return;
    done = true;

    const sync::CommandType types[] = {
        {kSetField,     "Set field",          &ApplySetField,     &DescribeSetField},
        {kSetProduct,   "Set product",        &ApplySetProduct,   &DescribeSetProduct},
        {kSetRelation,  "Set relation",       &ApplySetRelation,  &DescribeSetRelation},
        {kAnnex,        "Annex",              &ApplyAnnex,        &DescribeAnnex},
        {kLiberate,     "Liberate",           &ApplyLiberate,     &DescribeLiberate},
        {kColonize,     "Colonize",           &ApplyColonize,     &DescribeColonize},
        {kPaintHexes,   "Paint hexes",        &ApplyPaintHexes,   &DescribePaintHexes},
        {kSpawnUnits,   "Spawn units",        &ApplySpawnUnits,   &DescribeSpawnUnits},
        {kUnitField,    "Unit edit",          &ApplyUnitField,    &DescribeUnitField},
        {kRefillUnits,  "Refill units",       &ApplyRefillUnits,  &DescribeRefillUnits},
        {kCompleteTech, "Complete tech",      &ApplyCompleteTech, &DescribeCompleteTech},
        {kAllTech,      "Complete all tech",  &ApplyAllTech,      &DescribeAllTech},
    };
    for (const auto& t : types) sync::RegisterCommand(t);

    // ModState (0x0801..0x0804, 0x0901), then the areas. The registrar order is also the enforcer order
    // (mods.h, FEATURES_SPEC section 5): cheats, countries, government, diplomacy, units, map, tech.
    mods::detail::RegisterCommands();
    detail::RegisterCheatCommands();
    detail::RegisterCountryCommands();
    detail::RegisterGovernmentCommands();
    detail::RegisterDiplomacyCommands();
    detail::RegisterUnitCommands();
    detail::RegisterMapCommands();
    detail::RegisterTechCommands();

    const game::Capability& caps = game::Caps();
    SC_INFO(kLog, "Registered %zu core edit commands plus the feature commands (read=%d actions=%d map=%d units=%d tech=%d lockstep=%d)",
            std::size(types), caps.read, caps.actions, caps.map, caps.units, caps.tech, caps.lockstep);
    if (!caps.read) SC_WARN(kLog, "Game memory not readable: every edit will be refused");

    detail::RegisterWatchSections();
    mods::detail::RegisterWatchSections();
}

void Shutdown() {
    std::vector<void (*)()> hooks;
    {
        std::lock_guard<std::mutex> lk(detail::g_shutdownMu);
        hooks.swap(detail::g_shutdownHooks);
    }
    for (void (*fn)() : hooks) {
        try {
            fn();
        } catch (...) {
            SC_ERROR(kLog, "a shutdown hook raised an exception");
        }
    }
}

// ================================================================ public submitters (UI thread)
bool SetRegionField(int region, std::string_view fieldName, int element, double value, std::string* why) {
    if (!GameReady(why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(region, cvp, why)) return false;
    if (!CheckAllowed(kCatCountries, Rule::Own, region, why)) return false;
    std::string err;
    const game::Field* f = CheckField(fieldName, element, value, err);
    if (!f) { SetWhy(why, err); return false; }
    // Integer fields are stored rounded: send the rounded value so the event log shows what is written.
    if (IsIntegerType(f->type)) value = std::round(value);
    wire::Writer w;
    w.u16(cvp).str(f->rawName.empty() ? f->name : f->rawName).i32(element).f64(value);
    return Send(kSetField, w, why);
}

bool SetProduct(int region, int product, int which, double value, std::string* why) {
    if (!GameReady(why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(region, cvp, why)) return false;
    if (!CheckAllowed(kCatCountries, Rule::Own, region, why)) return false;
    if (!ProductInRange(product)) { SetWhy(why, Printf("product %d out of range", product)); return false; }
    if (which != 0 && which != 1) { SetWhy(why, "which must be 0 (stock) or 1 (capacity)"); return false; }
    if (!std::isfinite(value) || value < 0.0 || value > 1e12) { SetWhy(why, "value must be between 0 and 1e12"); return false; }
    wire::Writer w;
    w.u16(cvp).i32(product).i32(which).f64(value);
    return Send(kSetProduct, w, why);
}

bool SetRelation(int a, int b, int kind, float value, bool symmetric, std::string* why) {
    if (!GameReady(why)) return false;
    uint16_t ca = 0, cb = 0;
    if (!RegionOk(a, ca, why, "first region") || !RegionOk(b, cb, why, "second region")) return false;
    if (a == b) { SetWhy(why, "pick two different regions"); return false; }
    if (!CheckAllowed(kCatDiplomacy, Rule::Own, a, why)) return false;
    if (kind < 0 || kind > 2) { SetWhy(why, "invalid relation kind"); return false; }
    if (!RelationValueOk(value)) { SetWhy(why, "relation value out of range"); return false; }
    wire::Writer w;
    w.u16(ca).u16(cb).i32(kind).f32(value).u8(symmetric ? 1 : 0);
    return Send(kSetRelation, w, why);
}

bool Annex(int conqueror, int target, std::string* why) {
    if (!GameReady(why)) return false;
    if (!Need(game::Caps().actions && game::Caps().map, "Annex", why)) return false;
    uint16_t cc = 0, ct = 0;
    if (!RegionOk(conqueror, cc, why, "conqueror") || !RegionOk(target, ct, why, "target")) return false;
    if (conqueror == target) { SetWhy(why, "a region cannot annex itself"); return false; }
    if (!CheckAllowed(kCatCountries, Rule::Host, conqueror, why)) return false;
    wire::Writer w;
    w.u16(cc).u16(ct);
    return Send(kAnnex, w, why);
}

bool Liberate(int region, std::string* why) {
    if (!GameReady(why)) return false;
    if (!Need(game::Caps().actions, "Liberate", why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(region, cvp, why)) return false;
    if (game::RegionMaster(region) == 0) { SetWhy(why, game::RegionName(region) + " is already independent"); return false; }
    if (!CheckAllowed(kCatCountries, Rule::Host, region, why)) return false;
    wire::Writer w;
    w.u16(cvp);
    return Send(kLiberate, w, why);
}

bool Colonize(int master, int target, std::string* why) {
    if (!GameReady(why)) return false;
    if (!Need(game::Caps().actions, "Colonize", why)) return false;
    uint16_t cm = 0, ct = 0;
    if (!RegionOk(master, cm, why, "master") || !RegionOk(target, ct, why, "target")) return false;
    if (master == target) { SetWhy(why, "a region cannot colonize itself"); return false; }
    if (game::RegionMaster(target) == master) { SetWhy(why, game::RegionName(target) + " is already a colony of " + game::RegionName(master)); return false; }
    if (game::RegionMaster(master) == target) { SetWhy(why, "cannot colonize your own master"); return false; }
    if (!CheckAllowed(kCatCountries, Rule::Host, master, why)) return false;
    wire::Writer w;
    w.u16(cm).u16(ct);
    return Send(kColonize, w, why);
}

bool PaintHexes(int region, const std::vector<std::pair<int16_t, int16_t>>& hexes, std::string* why) {
    if (!GameReady(why)) return false;
    if (!Need(game::Caps().map, "Map painting", why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(region, cvp, why)) return false;
    if (hexes.empty()) { SetWhy(why, "no hexes selected"); return false; }
    if (hexes.size() > kMaxPaintHexes) { SetWhy(why, Printf("at most %u hexes per edit", kMaxPaintHexes)); return false; }
    for (const auto& [x, y] : hexes)
        if (!HexInActiveMap(x, y)) { SetWhy(why, Printf("hex (%d, %d) is outside the map", x, y)); return false; }
    if (!CheckAllowed(kCatMap, Rule::Host, region, why)) return false;
    wire::Writer w;
    w.u16(cvp).u32((uint32_t)hexes.size());
    for (const auto& [x, y] : hexes) w.pod(x).pod(y);
    return Send(kPaintHexes, w, why);
}

bool SpawnUnits(int region, int design, int count, int x, int y, bool veteran, std::string* why) {
    if (!GameReady(why)) return false;
    if (!Need(game::Caps().units && game::Caps().actions, "Unit spawning", why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(region, cvp, why)) return false;
    if (!game::DesignValid(design)) { SetWhy(why, Printf("unit design %d is not valid", design)); return false; }
    if (count < 1 || count > kMaxSpawnCount) { SetWhy(why, Printf("count must be 1..%d", kMaxSpawnCount)); return false; }
    if (!HexInActiveMap(x, y)) { SetWhy(why, Printf("hex (%d, %d) is outside the map", x, y)); return false; }
    if (!CheckAllowed(kCatMilitary, Rule::Own, region, why)) return false;
    wire::Writer w;
    w.u16(cvp).i32(design).i32(count).i32(x).i32(y).u8(veteran ? 1 : 0);
    return Send(kSpawnUnits, w, why);
}

bool SetUnitField(uint32_t unitId, int kind, float value, std::string* why) {
    if (!GameReady(why)) return false;
    if (!Need(game::Caps().units, "Unit editing", why)) return false;
    if (unitId == 0) { SetWhy(why, "invalid unit id"); return false; }
    game::UnitInfo u{};
    if (!FindUnit(unitId, u)) { SetWhy(why, Printf("unit #%u not found", unitId)); return false; }
    if (!CheckAllowed(kCatMilitary, Rule::Own, u.owner, why)) return false;
    std::string err;
    if (!UnitValueOk(kind, value, &u, err)) { SetWhy(why, err); return false; }
    wire::Writer w;
    w.u32(unitId).i32(kind).f32(value);
    return Send(kUnitField, w, why);
}

bool RefillUnits(int region, std::string* why) {
    if (!GameReady(why)) return false;
    if (!Need(game::Caps().units, "Unit editing", why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(region, cvp, why)) return false;
    if (!CheckAllowed(kCatMilitary, Rule::Own, region, why)) return false;
    wire::Writer w;
    w.u16(cvp);
    return Send(kRefillUnits, w, why);
}

bool CompleteTech(int region, int tech, std::string* why) {
    if (!GameReady(why)) return false;
    if (!Need(game::Caps().tech, "Technology editing", why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(region, cvp, why)) return false;
    if (tech < 0 || tech >= game::TechCount()) { SetWhy(why, Printf("tech %d out of range", tech)); return false; }
    if (game::TechKnown(region, tech)) { SetWhy(why, TechLabel(tech) + " is already researched"); return false; }
    if (!CheckAllowed(kCatTechnology, Rule::Own, region, why)) return false;
    wire::Writer w;
    w.u16(cvp).i32(tech);
    return Send(kCompleteTech, w, why);
}

bool CompleteAllTech(int region, std::string* why) {
    if (!GameReady(why)) return false;
    if (!Need(game::Caps().tech, "Technology editing", why)) return false;
    uint16_t cvp = 0;
    if (!RegionOk(region, cvp, why)) return false;
    if (!CheckAllowed(kCatTechnology, Rule::Own, region, why)) return false;
    wire::Writer w;
    w.u16(cvp);
    return Send(kAllTech, w, why);
}

} // namespace sc::edits
