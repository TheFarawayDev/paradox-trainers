// World > Map (FEATURES_SPEC 2.6 and 2.5 M7): map facts, a hex edit tool (owner, terrain, raw resources,
// population, loyalty, roads and rails, facilities) with a single hex / radius / rectangle brush, an
// ownership minimap, hovered and selected hex details and the global minimum hex supply.
//
// Everything here only reads game memory; changes go through game::edits (sync commands), so they apply
// on every PC in multiplayer. The minimap samples hex owners onto a grid of at most 256 x 128 cells,
// spread over several frames (kRowsPerFrame rows each) and refreshed at most every 2 s; the finished grid
// is turned into horizontal runs of equal owner so drawing costs a few thousand rectangles at most.
#include "ui/ui.h"
#include "imgui_internal.h"
#include "core/core.h"
#include "game/game.h"
#include "game/edits.h"
#include "game/mods.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sc::ui {
void RegisterMapPage();

namespace {

constexpr int kMaxW = 256, kMaxH = 128;
constexpr int kRowsPerFrame = 12;
constexpr double kRebuildEvery = 2.0;
constexpr double kHexRefresh = 0.25;
constexpr int kMaxRadius = 16;
constexpr int kMaxRect = 64;
constexpr int kMaxSlot = 31;   // facility slots 0..31 (edits_map.cpp validates the same range)
constexpr int kDesignScanPerFrame = 2048;
constexpr uint32_t kMaxPopulation = 0xFFFCu << 12;

enum Mode : int { kModeOwner, kModeTerrain, kModeResource, kModePopulation, kModeLoyalty, kModeTransport, kModeFacility, kModeCount };
constexpr const char* kModeLabels[kModeCount] = {"Owner", "Terrain", "Resources", "Population", "Loyalty", "Transport", "Facility"};
enum Shape : int { kShapeSingle, kShapeRadius, kShapeRect };
constexpr const char* kShapeLabels[] = {"Single hex", "Radius", "Rectangle"};
constexpr const char* kTransportLabels[] = {"Build road", "Build rail", "Remove", "Destroy", "Repair"};
constexpr const char* kLevelLabels[] = {"None", "Low", "Medium", "High"};
constexpr const char* kUnitPolicyLabels[] = {"Skip those hexes", "Destroy the units"};

ImVec4 Alpha(ImVec4 c, float a) { c.w *= a; return c; }
ImU32 Col(ImVec4 c) { return ImGui::GetColorU32(c); }

// Stable, readable colour per region index (muted on the dark theme).
ImVec4 RegionColor(int index) {
    uint32_t h = static_cast<uint32_t>(index) * 2654435761u;
    h ^= h >> 15;
    h *= 2246822519u;
    h ^= h >> 13;
    const float hue = static_cast<float>(h % 360u) / 360.0f;
    const float sat = 0.38f + static_cast<float>((h >> 9) % 20u) / 100.0f;
    const float val = 0.50f + static_cast<float>((h >> 17) % 18u) / 100.0f;
    float r = 0, g = 0, b = 0;
    ImGui::ColorConvertHSVtoRGB(hue, sat, val, r, g, b);
    return ImVec4(r, g, b, 1.0f);
}

std::string Fmt(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return buf;
}

// ---------------------------------------------------------------- countries (sorted, refreshed every second)
struct RegionRow { int index = 0; std::string name; };
struct RegionCache {
    double at = -1.0;
    int maxIndex = -1;
    std::vector<RegionRow> rows;
    std::vector<std::string> names;   // by runtime index
};
RegionCache& Regions() {
    static RegionCache c;
    const double now = NowSeconds();
    const int maxIdx = game::RegionMaxIndex();
    if (c.at >= 0.0 && now - c.at < 1.0 && maxIdx == c.maxIndex) return c;
    c.at = now;
    c.maxIndex = maxIdx;
    c.rows.clear();
    c.names.assign(static_cast<size_t>(std::clamp(maxIdx, 0, 0x3FF) + 1), std::string());
    for (int i = 1; i <= maxIdx && i <= 0x3FF; ++i) {
        if (!game::RegionActive(i)) continue;
        RegionRow r;
        r.index = i;
        r.name = game::RegionName(i);
        if (r.name.empty()) r.name = "Region " + std::to_string(game::RegionCvpId(i));
        c.names[static_cast<size_t>(i)] = r.name;
        c.rows.push_back(std::move(r));
    }
    std::sort(c.rows.begin(), c.rows.end(), [](const RegionRow& a, const RegionRow& b) {
        const int cmp = _stricmp(a.name.c_str(), b.name.c_str());
        return cmp != 0 ? cmp < 0 : a.index < b.index;
    });
    return c;
}
std::string RegionName(int index) {
    const RegionCache& c = Regions();
    if (index <= 0 || static_cast<size_t>(index) >= c.names.size() || c.names[static_cast<size_t>(index)].empty()) return "-";
    return c.names[static_cast<size_t>(index)];
}

bool ContainsNoCase(std::string_view hay, const char* needle) {
    if (!needle || !*needle) return true;
    const size_t n = std::strlen(needle);
    if (n > hay.size()) return false;
    for (size_t i = 0; i + n <= hay.size(); ++i) {
        size_t j = 0;
        while (j < n && std::tolower(static_cast<unsigned char>(hay[i + j])) == std::tolower(static_cast<unsigned char>(needle[j]))) ++j;
        if (j == n) return true;
    }
    return false;
}

// Searchable country picker on the kit combo. noneLabel: index 0 is selectable under that name.
bool RegionPicker(const char* id, int* region, const char* noneLabel) {
    static char filter[96] = {};
    const int player = game::PlayerRegion();
    std::string preview = (*region == 0 && noneLabel) ? std::string(noneLabel) : RegionName(*region);
    if (*region > 0 && *region == player) preview += " (you)";
    const float width = ImGui::CalcItemWidth();
    ImGui::SetNextWindowSizeConstraints(ImVec2(std::max(width, w::Px(240)), 0), ImVec2(FLT_MAX, FLT_MAX));
    bool changed = false;
    if (w::BeginCombo(id, preview.c_str(), ImGuiComboFlags_HeightLargest)) {
        if (ImGui::IsWindowAppearing()) {
            filter[0] = '\0';
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(-FLT_MIN);
        w::SearchBox("##search", filter, sizeof(filter), "Search countries");
        if (ImGui::BeginChild("##list", ImVec2(0, w::Px(280)), ImGuiChildFlags_None)) {
            if (noneLabel && filter[0] == '\0' && w::ComboItem(noneLabel, *region == 0)) {
                changed = *region != 0;
                *region = 0;
                ImGui::CloseCurrentPopup();
            }
            int shown = 0;
            for (const RegionRow& r : Regions().rows) {
                if (!ContainsNoCase(r.name, filter)) continue;
                ++shown;
                ImGui::PushID(r.index);
                const std::string label = r.index == player ? r.name + " (you)" : r.name;
                if (w::ComboItem(label.c_str(), *region == r.index)) {
                    changed = *region != r.index;
                    *region = r.index;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::PopID();
            }
            if (shown == 0) w::Muted("No country matches.");
        }
        ImGui::EndChild();
        w::EndCombo();
    }
    return changed;
}

// Segmented control when every option fits at its natural width, otherwise a combo (narrow windows).
// Width: the next item width (form value column) or the full available width.
bool Choice(const char* id, int* current, const char* const labels[], int count) {
    const bool hasWidth = (ImGui::GetCurrentContext()->NextItemData.HasFlags & ImGuiNextItemDataFlags_HasWidth) != 0;
    const float width = hasWidth ? ImGui::CalcItemWidth() : ImGui::GetContentRegionAvail().x;
    float widest = 0.0f;
    for (int i = 0; i < count; ++i) widest = std::max(widest, w::ButtonW(labels[i]));
    ImGui::SetNextItemWidth(width);
    if (widest * static_cast<float>(count) <= width) return w::Segmented(id, current, labels, count);
    return w::Combo(id, current, labels, count);
}

// ---------------------------------------------------------------- minimap
struct Run {
    uint16_t x0, x1, y;   // [x0, x1) in minimap cells
    uint16_t owner;
};

struct Minimap {
    int mapW = 0, mapH = 0;
    int mw = 0, mh = 0;                      // minimap grid
    std::vector<uint16_t> building;          // mw*mh, filled row by row
    int buildRow = -1;                       // -1 idle
    double lastDone = -1e9;
    std::vector<Run> runs;                   // finished grid
    int readyW = 0, readyH = 0;
    int readyMapW = 0, readyMapH = 0;        // map size the finished grid was sampled from
    int ownersSeen = 0;
};

int SampleX(const Minimap& m, int col) { return std::min(m.mapW - 1, static_cast<int>((static_cast<double>(col) + 0.5) * m.mapW / m.mw)); }
int SampleY(const Minimap& m, int row) { return std::min(m.mapH - 1, static_cast<int>((static_cast<double>(row) + 0.5) * m.mapH / m.mh)); }

void FinishBuild(Minimap& m) {
    m.runs.clear();
    std::vector<bool> seen(1024, false);
    int distinct = 0;
    for (int y = 0; y < m.mh; ++y) {
        int x = 0;
        while (x < m.mw) {
            const uint16_t o = m.building[static_cast<size_t>(y * m.mw + x)];
            int x1 = x + 1;
            while (x1 < m.mw && m.building[static_cast<size_t>(y * m.mw + x1)] == o) ++x1;
            if (o != 0) {
                m.runs.push_back(Run{static_cast<uint16_t>(x), static_cast<uint16_t>(x1), static_cast<uint16_t>(y), o});
                if (o < seen.size() && !seen[o]) {
                    seen[o] = true;
                    ++distinct;
                }
            }
            x = x1;
        }
    }
    m.readyW = m.mw;
    m.readyH = m.mh;
    m.readyMapW = m.mapW;
    m.readyMapH = m.mapH;
    m.ownersSeen = distinct;
    m.buildRow = -1;
    m.lastDone = NowSeconds();
}

void StepMinimap(Minimap& m, const game::MapInfo& mi) {
    if (mi.width <= 0 || mi.height <= 0) return;
    const double now = NowSeconds();
    if (m.buildRow < 0) {
        const bool sizeChanged = mi.width != m.mapW || mi.height != m.mapH;
        if (!sizeChanged && now - m.lastDone < kRebuildEvery) return;
        m.mapW = mi.width;
        m.mapH = mi.height;
        // Keep the map's aspect ratio within 256 x 128 cells.
        const double scale = std::max({1.0, static_cast<double>(mi.width) / kMaxW, static_cast<double>(mi.height) / kMaxH});
        m.mw = std::max(1, static_cast<int>(std::floor(mi.width / scale)));
        m.mh = std::max(1, static_cast<int>(std::floor(mi.height / scale)));
        m.building.assign(static_cast<size_t>(m.mw * m.mh), 0);
        m.buildRow = 0;
    }
    const int end = std::min(m.mh, m.buildRow + kRowsPerFrame);
    for (int y = m.buildRow; y < end; ++y) {
        const int hy = SampleY(m, y);
        for (int x = 0; x < m.mw; ++x) {
            const int o = game::HexOwner(SampleX(m, x), hy);
            m.building[static_cast<size_t>(y * m.mw + x)] = static_cast<uint16_t>(std::clamp(o, 0, 0xFFFF));
        }
    }
    m.buildRow = end;
    if (m.buildRow >= m.mh) FinishBuild(m);
}

// ---------------------------------------------------------------- page state
struct HexCache {
    bool has = false;            // coordinates known
    int x = 0, y = 0;
    edits::HexDetail d;
    double at = -1e9;
};

struct FacilityRow { int id = 0; std::string name; };

struct PageState {
    bool init = false;
    Minimap mm;
    int mode = kModeOwner;
    int shape = kShapeSingle;
    int radius = 2;
    int rectW = 5, rectH = 3;
    int region = 0;               // owner / road owner / facility owner
    int loyalty = 0;              // 0 = none
    int terrain = 0;
    int unitPolicy = edits::kTerrainRefuseOccupied;
    int product = 0;
    int level = 2;
    double population = 25000.0;
    int transportOp = edits::kBuildRoad;
    bool force = false;
    int facility = 0;             // design id
    int slot = -1;
    bool instant = true, container = true, ignoreOwner = false;
    bool hasSel = false;
    int selX = 0, selY = 0;
    int minSupply = 0;
    uint32_t minSupplyRev = 0xFFFFFFFFu;
    HexCache hov, sel;
    // facility design list (scanned in chunks, then sorted by name)
    std::vector<FacilityRow> facilities;
    int facScan = 1;
    bool facDone = false;
};

PageState& St() {
    static PageState s;
    return s;
}

void RefreshHex(HexCache& c, bool has, int x, int y) {
    const double now = NowSeconds();
    if (has == c.has && (!has || (x == c.x && y == c.y)) && now - c.at < kHexRefresh) return;
    c.has = has;
    c.x = x;
    c.y = y;
    c.at = now;
    c.d = edits::HexDetail{};
    if (has) edits::ReadHex(x, y, c.d);
}

void ScanFacilities(PageState& ps) {
    if (ps.facDone) return;
    const int maxId = game::DesignMaxId();
    const int end = std::min(maxId, ps.facScan + kDesignScanPerFrame - 1);
    for (int id = ps.facScan; id <= end; ++id) {
        game::DesignInfo di;
        if (!game::ReadDesign(id, di) || !di.facility || di.noBuild || di.name.empty()) continue;
        ps.facilities.push_back({id, di.name});
    }
    ps.facScan = end + 1;
    if (ps.facScan > maxId) {
        std::sort(ps.facilities.begin(), ps.facilities.end(), [](const FacilityRow& a, const FacilityRow& b) {
            const int c = _stricmp(a.name.c_str(), b.name.c_str());
            return c != 0 ? c < 0 : a.id < b.id;
        });
        ps.facDone = true;
    }
}

std::string FacilityName(const PageState& ps, int id) {
    if (id <= 0) return "Choose a facility";
    for (const FacilityRow& f : ps.facilities)
        if (f.id == id) return f.name;
    const std::string n = game::DesignName(id);
    return n.empty() ? "Design " + std::to_string(id) : n;
}

// ---------------------------------------------------------------- brush
// Hex distance on this map's layout (odd columns sit half a hex lower): offset to axial, then cube distance.
int HexDistance(int x0, int y0, int x1, int y1) {
    const int q0 = x0, r0 = y0 - (x0 - (x0 & 1)) / 2;
    const int q1 = x1, r1 = y1 - (x1 - (x1 & 1)) / 2;
    const int dq = q1 - q0, dr = r1 - r0;
    return (std::abs(dq) + std::abs(dr) + std::abs(dq + dr)) / 2;
}

edits::HexList BrushHexes(const PageState& ps, int cx, int cy, const game::MapInfo& mi) {
    edits::HexList out;
    auto add = [&](int x, int y) {
        if (y < 0 || y >= mi.height) return;
        if (x < 0 || x >= mi.width) {
            if (!mi.wrapX) return;
            x = ((x % mi.width) + mi.width) % mi.width;
        }
        out.emplace_back(static_cast<int16_t>(x), static_cast<int16_t>(y));
    };
    if (ps.shape == kShapeSingle) {
        add(cx, cy);
    } else if (ps.shape == kShapeRadius) {
        const int r = std::clamp(ps.radius, 1, kMaxRadius);
        for (int x = cx - r; x <= cx + r; ++x)
            for (int y = cy - r - 1; y <= cy + r + 1; ++y)
                if (HexDistance(cx, cy, x, y) <= r) add(x, y);
    } else {
        const int wdt = std::clamp(ps.rectW, 1, kMaxRect), hgt = std::clamp(ps.rectH, 1, kMaxRect);
        const int x0 = cx - (wdt - 1) / 2, y0 = cy - (hgt - 1) / 2;
        for (int y = y0; y < y0 + hgt; ++y)
            for (int x = x0; x < x0 + wdt; ++x) add(x, y);
    }
    return out;
}

bool UsesBrush(const PageState& ps) {
    if (ps.mode == kModeFacility) return false;
    if (ps.mode == kModeTransport && ps.transportOp <= edits::kBuildRail) return false;
    return true;
}
bool IsRouteMode(const PageState& ps) { return ps.mode == kModeTransport && ps.transportOp <= edits::kBuildRail; }

// ---------------------------------------------------------------- availability (signatures) and permission
bool ModeReady(const PageState& ps, std::string* why) {
    auto need = [&](std::initializer_list<const char*> names) {
        for (const char* n : names)
            if (!sigs::Ok(n)) {
                if (why) *why = Fmt("Unavailable: the signature %s did not resolve for this game build (see Tools, Offsets).", n);
                return false;
            }
        return true;
    };
    switch (ps.mode) {
    case kModeOwner:
        if (!game::Caps().actions) {
            if (why) *why = "Unavailable: the game's action functions did not resolve.";
            return false;
        }
        return need({"set_hex_owner"});
    case kModeTerrain:
        return need({"terrain_table", "transport_remove"}) && (ps.unitPolicy == edits::kTerrainRefuseOccupied || need({"destroy_unit"}));
    case kModeTransport:
        if (ps.transportOp <= edits::kBuildRail)
            return need({"build_transport", "wmdata_ptr", "wm_off_road_design", "wm_off_rail_design", "hex_dir_dx", "hex_dir_dy_even",
                         "hex_dir_dy_odd"});
        return ps.transportOp != edits::kTransportRemove || need({"transport_remove"});
    case kModeFacility: return need({"build_facility"});
    default: return true;
    }
}

// UI permission (best case for "own hexes" rules; the submitter re-checks with the real hexes).
bool ModeAllowed(const PageState& ps, std::string* why) {
    using edits::Rule;
    switch (ps.mode) {
    case kModeTransport:
    case kModeFacility: return edits::Allowed(edits::kCatMap, Rule::Own, ps.region, why);
    case kModeLoyalty: return edits::Allowed(edits::kCatMap, Rule::Host, ps.loyalty, why);
    default: return edits::Allowed(edits::kCatMap, Rule::Host, 0, why);
    }
}

bool NeedsRegion(const PageState& ps) { return ps.mode == kModeOwner || ps.mode == kModeTransport || ps.mode == kModeFacility; }

// ---------------------------------------------------------------- applying
void Report(bool ok, const std::string& why, const std::string& what) {
    if (ok) {
        if (game::IsMultiplayer()) Toast(ToastKind::Success, "%s. It applies at the next lockstep tick.", what.c_str());
        else Toast(ToastKind::Success, "%s", what.c_str());
    } else {
        Toast(ToastKind::Error, "%s refused: %s", what.c_str(), why.empty() ? "the edit could not be queued" : why.c_str());
    }
}

std::string HexCount(size_t n) { return n == 1 ? std::string("1 hex") : w::Number(static_cast<double>(n)) + " hexes"; }

void ApplyAt(PageState& ps, int x, int y, const game::MapInfo& mi) {
    if (x < 0 || y < 0 || x >= mi.width || y >= mi.height) {
        Toast(ToastKind::Warning, "Hex %d, %d is outside the map", x, y);
        return;
    }
    if (NeedsRegion(ps) && ps.region <= 0) {
        Toast(ToastKind::Warning, "Choose a country first");
        return;
    }
    std::string why;
    bool ok = false;
    std::string what;
    const edits::HexList hexes = BrushHexes(ps, x, y, mi);
    const std::string where = hexes.size() == 1 ? Fmt("hex %d, %d", x, y) : HexCount(hexes.size()) + Fmt(" around %d, %d", x, y);
    switch (ps.mode) {
    case kModeOwner:
        ok = edits::PaintHexes(ps.region, hexes, &why);
        what = "Gave " + where + " to " + RegionName(ps.region);
        break;
    case kModeTerrain:
        ok = edits::PaintTerrain(ps.terrain, ps.unitPolicy, hexes, &why);
        what = "Painted " + where + " as " + edits::TerrainName(ps.terrain);
        break;
    case kModeResource:
        ok = edits::SetHexResource(ps.product, ps.level, hexes, &why);
        what = "Set " + edits::RawResourceName(ps.product) + " to " + kLevelLabels[ps.level] + " on " + where;
        break;
    case kModePopulation: {
        const uint32_t pop = static_cast<uint32_t>(std::clamp(ps.population, 0.0, static_cast<double>(kMaxPopulation)));
        ok = edits::SetHexPopulation(pop, hexes, &why);
        what = "Set the population of " + where + " to " + w::Number(edits::DecodePopulation(edits::EncodePopulation(pop)));
        break;
    }
    case kModeLoyalty:
        ok = edits::SetHexLoyalty(ps.loyalty, hexes, &why);
        what = ps.loyalty > 0 ? "Made " + where + " loyal to " + RegionName(ps.loyalty) : "Cleared the loyalty of " + where;
        break;
    case kModeTransport:
        if (IsRouteMode(ps)) {
            if (!ps.hasSel) {
                Toast(ToastKind::Warning, "Select the start hex first");
                return;
            }
            const edits::HexList route = {{static_cast<int16_t>(ps.selX), static_cast<int16_t>(ps.selY)},
                                          {static_cast<int16_t>(x), static_cast<int16_t>(y)}};
            ok = edits::Transport(ps.transportOp, ps.region, ps.force, route, &why);
            what = Fmt("%s from %d, %d to %d, %d", ps.transportOp == edits::kBuildRoad ? "Road" : "Rail", ps.selX, ps.selY, x, y);
        } else {
            ok = edits::Transport(ps.transportOp, ps.region, false, hexes, &why);
            static const char* const kDone[] = {"", "", "Removed roads and rails on ", "Destroyed roads and rails on ",
                                                "Repaired roads and rails on "};
            what = std::string(kDone[ps.transportOp]) + where;
        }
        break;
    case kModeFacility: {
        uint8_t flags = 0;
        if (ps.instant) flags |= edits::kFacilityInstant;
        if (ps.container) flags |= edits::kFacilityWithContainer;
        if (ps.ignoreOwner) flags |= edits::kFacilityIgnoreOwner;
        if (ps.facility <= 0) {
            Toast(ToastKind::Warning, "Choose a facility first");
            return;
        }
        ok = edits::BuildFacility(ps.region, ps.facility, x, y, ps.slot, flags, &why);
        what = "Placed " + FacilityName(ps, ps.facility) + Fmt(" at %d, %d", x, y);
        break;
    }
    default: return;
    }
    Report(ok, why, what);
    if (ok) {
        ps.mm.lastDone = -1e9;   // refresh the minimap soon
        ps.hov.at = ps.sel.at = -1e9;
    }
}

// ---------------------------------------------------------------- cards
void DrawFacts(PageState& ps, const game::MapInfo& mi) {
    w::BeginCard("##mapfacts");
    const int cols = ImGui::GetContentRegionAvail().x >= w::Px(720) ? 4 : 2;
    if (w::BeginColumns("##mapstats", cols)) {
        w::NextColumn();
        w::Stat("Map size", Fmt("%d x %d", mi.width, mi.height).c_str(),
                (w::Number(static_cast<double>(mi.width) * mi.height) + (mi.wrapX ? " hexes, wraps" : " hexes")).c_str());
        w::NextColumn();
        if (ps.hov.has) {
            const int o = ps.hov.d.valid ? ps.hov.d.owner : game::HexOwner(ps.hov.x, ps.hov.y);
            w::Stat("Hovered hex", Fmt("%d, %d", ps.hov.x, ps.hov.y).c_str(), o > 0 ? RegionName(o).c_str() : "Unowned",
                    o > 0 && o == game::PlayerRegion() ? theme::Accent() : ImVec4(0, 0, 0, 0));
        } else {
            w::Stat("Hovered hex", "-", "Point at the game map");
        }
        w::NextColumn();
        if (ps.hasSel) {
            const int o = ps.sel.d.valid ? ps.sel.d.owner : game::HexOwner(ps.selX, ps.selY);
            w::Stat("Selected hex", Fmt("%d, %d", ps.selX, ps.selY).c_str(), o > 0 ? RegionName(o).c_str() : "Unowned",
                    o > 0 && o == game::PlayerRegion() ? theme::Accent() : ImVec4(0, 0, 0, 0));
        } else {
            w::Stat("Selected hex", "-", "Click the ownership map");
        }
        w::NextColumn();
        w::Stat("Countries with land", w::Number(ps.mm.ownersSeen).c_str(), "Seen on the ownership map");
        w::EndColumns();
    }
    w::EndCard();
}

void DrawModeForm(PageState& ps, const game::MapInfo& mi) {
    w::BeginForm("##toolform");
    switch (ps.mode) {
    case kModeOwner:
        w::FormRow("Country", "The new owner, set with the game's own hex owner routine.");
        RegionPicker("##owner", &ps.region, nullptr);
        break;
    case kModeTerrain: {
        w::FormRow("Terrain", "Terrain types in the order of the game's terrain file.");
        if (w::BeginCombo("##terrain", edits::TerrainName(ps.terrain).c_str(), ImGuiComboFlags_HeightLarge)) {
            for (int t = 0; t < edits::TerrainCount(); ++t) {
                ImGui::PushID(t);
                if (w::ComboItem(edits::TerrainName(t).c_str(), ps.terrain == t)) ps.terrain = t;
                ImGui::PopID();
            }
            w::EndCombo();
        }
        w::FormRow("Units in the way", "Only matters where a hex turns from land into water or back. Facilities always stay.");
        Choice("##unitpolicy", &ps.unitPolicy, kUnitPolicyLabels, 2);
        break;
    }
    case kModeResource: {
        w::FormRow("Resource", "Raw resource deposits of the hex. The product names are not fully confirmed.");
        const std::string names[edits::kRawResourceCount] = {
            edits::RawResourceName(0), edits::RawResourceName(1), edits::RawResourceName(2), edits::RawResourceName(3),
            edits::RawResourceName(4), edits::RawResourceName(5), edits::RawResourceName(6), edits::RawResourceName(7),
        };
        const char* items[edits::kRawResourceCount];
        for (int i = 0; i < edits::kRawResourceCount; ++i) items[i] = names[i].c_str();
        w::Combo("##product", &ps.product, items, edits::kRawResourceCount);
        w::FormRow("Level", "The game reads the level when a facility is built on the hex.");
        Choice("##level", &ps.level, kLevelLabels, 4);
        break;
    }
    case kModePopulation: {
        w::FormRow("Population", "People living on each hex of the brush.");
        w::InputNumber("##pop", &ps.population, 0, 0.0, static_cast<double>(kMaxPopulation));
        const uint32_t pop = static_cast<uint32_t>(std::clamp(ps.population, 0.0, static_cast<double>(kMaxPopulation)));
        const uint32_t stored = edits::DecodePopulation(edits::EncodePopulation(pop));
        w::FormText("Stored as", (w::Number(stored) + (stored != pop ? " (the game rounds large values)" : "")).c_str(),
                    stored != pop ? theme::TextMuted() : ImVec4(0, 0, 0, 0));
        break;
    }
    case kModeLoyalty:
        w::FormRow("Loyal to", "The country the people of the hex feel loyal to.");
        RegionPicker("##loyalty", &ps.loyalty, "No country");
        break;
    case kModeTransport:
        w::FormRow("Operation");
        Choice("##op", &ps.transportOp, kTransportLabels, 5);
        w::FormRow("Country", "Builds for this country. Clients may only edit hexes their own country owns.");
        RegionPicker("##troad", &ps.region, nullptr);
        if (IsRouteMode(ps)) {
            w::FormText("Route", ps.hasSel ? Fmt("From hex %d, %d to the target hex", ps.selX, ps.selY).c_str()
                                           : "Select the start hex first, then target the end hex");
            w::FormRow("Force placement", "When the game refuses a link, place the segment directly. No bridge is built.");
            w::Toggle("##force", &ps.force);
        }
        break;
    case kModeFacility: {
        ScanFacilities(ps);
        w::FormRow("Facility", "Facility designs that can be built. The bridge is listed first.");
        const std::string preview = FacilityName(ps, ps.facility);
        ImGui::SetNextWindowSizeConstraints(ImVec2(std::max(ImGui::CalcItemWidth(), w::Px(260)), 0), ImVec2(FLT_MAX, FLT_MAX));
        if (w::BeginCombo("##facility", preview.c_str(), ImGuiComboFlags_HeightLargest)) {
            static char filter[96] = {};
            if (ImGui::IsWindowAppearing()) {
                filter[0] = '\0';
                ImGui::SetKeyboardFocusHere();
            }
            ImGui::SetNextItemWidth(-FLT_MIN);
            w::SearchBox("##search", filter, sizeof(filter), "Search facilities");
            if (ImGui::BeginChild("##list", ImVec2(0, w::Px(280)), ImGuiChildFlags_None)) {
                const int bridge = edits::BridgeDesign();
                if (bridge > 0 && ContainsNoCase("Bridge", filter) && w::ComboItem("Bridge", ps.facility == bridge)) {
                    ps.facility = bridge;
                    ImGui::CloseCurrentPopup();
                }
                int shown = 0;
                for (const FacilityRow& f : ps.facilities) {
                    if (f.id == bridge || !ContainsNoCase(f.name, filter)) continue;
                    ++shown;
                    ImGui::PushID(f.id);
                    if (w::ComboItem(f.name.c_str(), ps.facility == f.id)) {
                        ps.facility = f.id;
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::PopID();
                }
                if (!ps.facDone) w::Muted("Reading the design table.");
                else if (shown == 0 && bridge <= 0) w::Muted("No facility matches.");
            }
            ImGui::EndChild();
            w::EndCombo();
        }
        w::FormRow("Owner", "Clients may only place facilities on hexes their own country owns.");
        RegionPicker("##fowner", &ps.region, nullptr);
        w::FormRow("Slot", "Facility slot on the hex. Automatic lets the game choose a free one.");
        {
            static std::string slotNames[kMaxSlot + 2];
            static const char* slotItems[kMaxSlot + 2] = {};
            if (!slotItems[0]) {
                slotNames[0] = "Automatic";
                for (int i = 0; i <= kMaxSlot; ++i) slotNames[i + 1] = "Slot " + std::to_string(i);
                for (int i = 0; i < kMaxSlot + 2; ++i) slotItems[i] = slotNames[i].c_str();
            }
            int pick = std::clamp(ps.slot, -1, kMaxSlot) + 1;
            if (w::Combo("##slot", &pick, slotItems, kMaxSlot + 2)) ps.slot = pick - 1;
        }
        w::FormRow("Complete tomorrow", "Starts at full strength and finishes on the next daily tick.");
        w::Toggle("##instant", &ps.instant);
        w::FormRow("Build container first", "Places the base the facility needs (for example an air base) when the hex lacks it.");
        w::Toggle("##container", &ps.container);
        w::FormRow("Ignore hex owner", "Allows placing on a hex another country owns. Host only in multiplayer.");
        w::Toggle("##ignoreowner", &ps.ignoreOwner);
        break;
    }
    default: break;
    }
    if (UsesBrush(ps)) {
        w::FormRow("Brush");
        Choice("##shape", &ps.shape, kShapeLabels, 3);
        if (ps.shape == kShapeRadius) {
            w::FormRow("Radius", "Hexes within this many steps of the target hex.");
            w::SliderInt("##radius", &ps.radius, 1, kMaxRadius);
        } else if (ps.shape == kShapeRect) {
            w::FormRow("Width", "Columns, centred on the target hex.");
            w::SliderInt("##rectw", &ps.rectW, 1, kMaxRect);
            w::FormRow("Height", "Rows, centred on the target hex.");
            w::SliderInt("##recth", &ps.rectH, 1, kMaxRect);
        }
    }
    (void)mi;
    w::EndForm();
}

const char* ModeNote(const PageState& ps) {
    switch (ps.mode) {
    case kModeTerrain:
        return "Nothing is recalculated after a terrain change: AI pathing may lag until the save is reloaded, and facilities on "
               "hexes that become water stay in place.";
    case kModePopulation: return "The owner's population totals are adjusted by the difference. This bookkeeping is not fully verified.";
    case kModeTransport:
        return IsRouteMode(ps) ? "Builds a complete link between each pair of neighbouring hexes along the shortest route."
                               : "Remove deletes roads and rails. Destroy marks them as damaged, Repair restores damaged or unfinished ones.";
    case kModeFacility: return "Uses the game's own placement rules. Build costs and their side effects are not fully verified.";
    default: return nullptr;
    }
}

void DrawTool(PageState& ps, const game::MapInfo& mi) {
    w::BeginCard("##tool");
    w::BeginCardHeader("Edit hexes", "change the hovered or the selected hex");
    if (ps.mode == kModePopulation || ps.mode == kModeFacility || (IsRouteMode(ps) && ps.force)) {
        w::CardHeaderRight();
        w::Badge("Experimental", theme::Warn());
    }
    w::EndCardHeader();

    ImGui::SetNextItemWidth(-FLT_MIN);
    Choice("##mode", &ps.mode, kModeLabels, kModeCount);
    w::VSpace(w::Gap());
    DrawModeForm(ps, mi);
    w::VSpace(w::Gap());

    std::string why;
    const bool ready = ModeReady(ps, &why);
    std::string denied;
    const bool allowed = ready && ModeAllowed(ps, &denied);
    const bool haveRegion = !NeedsRegion(ps) || ps.region > 0;
    const bool haveFacility = ps.mode != kModeFacility || ps.facility > 0;
    const bool canApply = ready && allowed && haveRegion && haveFacility;
    const bool hover = ps.hov.has;
    const char* blocked = !ready ? "This tool is unavailable for this game build"
                          : !allowed ? denied.c_str()
                          : !haveRegion ? "Choose a country first"
                          : !haveFacility ? "Choose a facility first"
                                          : nullptr;

    auto tip = [&](const char* ok, const char* missing, bool have) {
        if (!ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) return;
        if (blocked) ImGui::SetTooltip("%s", blocked);
        else if (!have) ImGui::SetTooltip("%s", missing);
        else if (ok) ImGui::SetTooltip("%s", ok);
    };

    const bool route = IsRouteMode(ps);
    w::BeginButtonRow(route ? 2 : 3);
    if (route) {
        ImGui::BeginDisabled(!canApply || !hover || !ps.hasSel);
        if (w::RowButton("Build to hovered hex", w::ButtonKind::Primary)) ApplyAt(ps, ps.hov.x, ps.hov.y, mi);
        ImGui::EndDisabled();
        tip(nullptr, ps.hasSel ? "Point at the game map first" : "Select the start hex first", hover && ps.hasSel);
    } else {
        const char* applyHover = ps.mode == kModeFacility ? "Place on hovered hex" : "Apply to hovered hex";
        const char* applySel = ps.mode == kModeFacility ? "Place on selected hex" : "Apply to selected hex";
        ImGui::BeginDisabled(!canApply || !hover);
        if (w::RowButton(applyHover, w::ButtonKind::Primary)) ApplyAt(ps, ps.hov.x, ps.hov.y, mi);
        ImGui::EndDisabled();
        tip(nullptr, "Point at the game map first", hover);
        ImGui::BeginDisabled(!canApply || !ps.hasSel);
        if (w::RowButton(applySel)) ApplyAt(ps, ps.selX, ps.selY, mi);
        ImGui::EndDisabled();
        tip(nullptr, "Select a hex first: click the ownership map or use Select hovered hex", ps.hasSel);
    }
    ImGui::BeginDisabled(!hover);
    if (w::RowButton("Select hovered hex")) {
        ps.hasSel = true;
        ps.selX = ps.hov.x;
        ps.selY = ps.hov.y;
    }
    ImGui::EndDisabled();
    w::EndButtonRow();

    // Page-local shortcut (not a global hotkey): only while this window has keyboard focus.
    const ImGuiIO& io = ImGui::GetIO();
    if (canApply && hover && !io.WantTextInput && !io.KeyCtrl && !io.KeyAlt &&
        ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::IsKeyPressed(ImGuiKey_P, false) && (!route || ps.hasSel))
        ApplyAt(ps, ps.hov.x, ps.hov.y, mi);

    w::VSpace(w::GapSm());
    std::string hint;
    if (blocked) hint = std::string(blocked) + ".";
    else if (UsesBrush(ps))
        hint = Fmt("Each use changes %s. Point at a hex on the game map and press P to apply it there.",
                   HexCount(BrushHexes(ps, mi.width / 2, mi.height / 2, mi).size()).c_str());
    else if (route) hint = "Point at the end hex on the game map and press P to build the route there.";
    else hint = "Point at a hex on the game map and press P to place the facility there.";
    if (const char* note = ModeNote(ps)) hint += std::string(" ") + note;
    if (game::IsMultiplayer()) hint += " In multiplayer, edits apply on every player's game at the next lockstep tick.";
    w::Caption(hint.c_str());
    w::EndCard();
}

std::string TransportText(bool present, bool incomplete, bool destroyed) {
    if (!present) return "None";
    if (destroyed) return "Damaged";
    if (incomplete) return "Unfinished";
    return "Yes";
}

void DrawDetails(PageState& ps) {
    w::BeginCard("##details");
    w::CardHeader("Hex details", "read from the game every quarter second");
    const edits::HexDetail* cols[2] = {ps.hov.has && ps.hov.d.valid ? &ps.hov.d : nullptr,
                                       ps.hasSel && ps.sel.d.valid ? &ps.sel.d : nullptr};
    if (w::BeginTable("##hexdetail", 3, 0, 0.0f, true)) {
        w::TableColumn("Property", -1.2f);
        w::TableColumn("Hovered hex", -1.0f, w::Align::Right);
        w::TableColumn("Selected hex", -1.0f, w::Align::Right);
        w::TableHeaders();
        // Hex facts, then one row per raw resource (deposit level).
        static const char* const kFacts[] = {"Coordinates", "Owner", "Loyal to", "Terrain", "Population",
                                             "Supply level", "Road", "Rail", "Units"};
        constexpr int kFactRows = static_cast<int>(std::size(kFacts));
        for (int r = 0; r < kFactRows + edits::kRawResourceCount; ++r) {
            const bool resource = r >= kFactRows;
            const std::string label = resource ? edits::RawResourceName(r - kFactRows) : std::string(kFacts[r]);
            w::TableRow();
            ImGui::TableNextColumn();
            w::CellText(label.c_str(), theme::TextMuted());
            for (const edits::HexDetail* d : cols) {
                ImGui::TableNextColumn();
                if (!d) {
                    w::CellText("-", theme::TextMuted());
                    continue;
                }
                std::string v;
                ImVec4 color(0, 0, 0, 0);
                bool mono = false;
                if (resource) {
                    const int level = d->resources[r - kFactRows] & 3;
                    v = level ? kLevelLabels[level] : "-";
                    if (level == 0) color = theme::TextMuted();
                } else {
                    switch (r) {
                    case 0: v = Fmt("%d, %d", d->x, d->y); mono = true; break;
                    case 1:
                        v = d->owner > 0 ? RegionName(d->owner) : "Unowned";
                        if (d->owner > 0 && d->owner == game::PlayerRegion()) color = theme::Accent();
                        break;
                    case 2: v = d->loyalty > 0 ? RegionName(d->loyalty) : "None"; break;
                    case 3: v = edits::TerrainName(d->terrain) + (d->navigable ? " (water)" : ""); break;
                    case 4: v = w::Number(d->population); mono = true; break;
                    case 5: v = w::Number(d->supply); mono = true; break;
                    case 6: v = TransportText(d->road, d->roadIncomplete, d->roadDestroyed); break;
                    case 7: v = TransportText(d->rail, d->railIncomplete, d->railDestroyed); break;
                    default: v = w::Number(d->units); mono = true; break;
                    }
                }
                if (mono) w::CellMono(v.c_str(), color);
                else w::CellText(v.c_str(), color);
            }
        }
        w::EndTable();
    }
    w::EndCard();
}

void LegendItem(ImVec4 color, const char* text) {
    w::StatusDot(color, 5.0f);
    ImGui::SameLine(0.0f, w::Px(w::tok::kSpace2));
    w::Muted(text);
}

void DrawMinimap(PageState& ps) {
    Minimap& m = ps.mm;
    w::BeginCard("##minimap");
    w::CardHeader("Ownership map", "click a hex to select it");
    if (m.readyW <= 0 || m.readyH <= 0 || m.readyMapW <= 0 || m.readyMapH <= 0) {
        const float frac = m.mh > 0 ? static_cast<float>(std::max(0, m.buildRow)) / static_cast<float>(m.mh) : 0.0f;
        w::ProgressBar(frac, "Reading the map");
        w::EndCard();
        return;
    }

    const float availW = ImGui::GetContentRegionAvail().x;
    float cell = availW / static_cast<float>(m.readyW);
    const float maxH = w::Px(420);
    if (cell * static_cast<float>(m.readyH) > maxH) cell = maxH / static_cast<float>(m.readyH);
    const ImVec2 size(std::floor(cell * static_cast<float>(m.readyW)), std::floor(cell * static_cast<float>(m.readyH)));
    if (!(size.x >= 1.0f && size.y >= 1.0f)) {   // collapsed / too narrow: InvisibleButton asserts on a zero size
        w::EndCard();
        return;
    }
    // Coordinates use the map size the finished grid was sampled from (a rebuild for a new map may already
    // be in progress with different dimensions).
    const int mapW = m.readyMapW, mapH = m.readyMapH;
    const ImVec2 o = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##mm", size);
    const bool hov = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(o, ImVec2(o.x + size.x, o.y + size.y), Col(theme::Surface2()), w::RadiusSm());

    const int player = game::PlayerRegion();
    const ImU32 cPlayer = Col(theme::Accent());
    ImU32 lastCol = 0;
    uint16_t lastOwner = 0xFFFF;
    for (const Run& r : m.runs) {
        if (r.owner != lastOwner) {
            lastOwner = r.owner;
            lastCol = r.owner == player ? cPlayer : Col(RegionColor(r.owner));
        }
        const float x0 = std::floor(o.x + cell * r.x0), x1 = std::floor(o.x + cell * r.x1);
        const float y0 = std::floor(o.y + cell * r.y), y1 = std::floor(o.y + cell * (r.y + 1));
        dl->AddRectFilled(ImVec2(x0, y0), ImVec2(std::max(x1, x0 + 1.0f), std::max(y1, y0 + 1.0f)), lastCol);
    }
    dl->AddRect(o, ImVec2(o.x + size.x, o.y + size.y), Col(theme::Border()), w::RadiusSm());

    auto toScreen = [&](int hx, int hy) {
        return ImVec2(o.x + (static_cast<float>(hx) + 0.5f) / static_cast<float>(mapW) * size.x,
                      o.y + (static_cast<float>(hy) + 0.5f) / static_cast<float>(mapH) * size.y);
    };
    const float stroke = w::Stroke();
    const float ring = w::Px(6);
    // Route preview (transport build): selected hex to hovered hex, unless it wraps around the map edge.
    if (IsRouteMode(ps) && ps.hasSel && ps.hov.has && std::abs(ps.hov.x - ps.selX) * 2 < mapW)
        dl->AddLine(toScreen(ps.selX, ps.selY), toScreen(ps.hov.x, ps.hov.y), Col(theme::Text()), stroke);
    if (ps.hov.has && ps.hov.x < mapW && ps.hov.y < mapH) {
        const ImVec2 c = toScreen(ps.hov.x, ps.hov.y);
        if (UsesBrush(ps) && ps.shape == kShapeRect) {
            // Brush outline: the rectangle the brush covers, at least as large as the hover ring.
            const int wdt = std::clamp(ps.rectW, 1, kMaxRect), hgt = std::clamp(ps.rectH, 1, kMaxRect);
            const float hw = std::max(ring, static_cast<float>(wdt) * 0.5f / static_cast<float>(mapW) * size.x);
            const float hh = std::max(ring, static_cast<float>(hgt) * 0.5f / static_cast<float>(mapH) * size.y);
            dl->AddRect(ImVec2(c.x - hw, c.y - hh), ImVec2(c.x + hw, c.y + hh), Col(theme::Text()), 0.0f, 0, stroke);
        } else {
            const float r = UsesBrush(ps) && ps.shape == kShapeRadius
                                ? std::max(ring, (static_cast<float>(ps.radius) + 0.5f) / static_cast<float>(mapW) * size.x)
                                : ring;
            dl->AddCircle(c, r, Col(theme::Text()), 0, stroke);
        }
    }
    if (ps.hasSel && ps.selX < mapW && ps.selY < mapH) {
        const ImVec2 c = toScreen(ps.selX, ps.selY);
        dl->AddCircle(c, ring, Col(theme::Bg()), 0, stroke * 2.0f);
        dl->AddCircle(c, ring, Col(theme::Info()), 0, stroke);
    }

    if (hov) {
        const ImVec2 mp = ImGui::GetIO().MousePos;
        const int hx = std::clamp(static_cast<int>((mp.x - o.x) / size.x * static_cast<float>(mapW)), 0, mapW - 1);
        const int hy = std::clamp(static_cast<int>((mp.y - o.y) / size.y * static_cast<float>(mapH)), 0, mapH - 1);
        const int owner = game::HexOwner(hx, hy);
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImGui::SetTooltip("%d, %d  %s", hx, hy, owner > 0 ? RegionName(owner).c_str() : "Unowned");
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
            ps.hasSel = true;
            ps.selX = hx;
            ps.selY = hy;
        }
    }
    if (m.buildRow >= 0) {
        // Thin progress line while the next refresh is sampled.
        const float frac = static_cast<float>(m.buildRow) / static_cast<float>(std::max(1, m.mh));
        dl->AddRectFilled(ImVec2(o.x, o.y + size.y - w::Px(2)), ImVec2(o.x + size.x * frac, o.y + size.y), Col(Alpha(theme::Accent(), 0.6f)));
    }

    w::VSpace(w::GapSm());
    LegendItem(theme::Accent(), "Your country");
    ImGui::SameLine(0.0f, w::Px(w::tok::kSpace4));
    LegendItem(RegionColor(7), "Other countries");
    ImGui::SameLine(0.0f, w::Px(w::tok::kSpace4));
    LegendItem(theme::Border(), "Unowned or sea");
    w::VSpace(w::GapSm());
    w::Caption(Fmt("Sampled on a %d x %d grid, one cell covers about %s hexes. White outline: the brush at the hovered hex. Blue ring: selected hex.", m.readyW,
                   m.readyH, w::Fixed(static_cast<double>(mapW) / m.readyW, 1).c_str())
                   .c_str());
    w::EndCard();
}

void DrawMinSupply(PageState& ps) {
    const uint32_t rev = mods::Revision();
    int active = 0;
    {
        static int cached = 0;
        if (rev != ps.minSupplyRev) {
            cached = mods::Snapshot().global.minHexSupply;
            if (ps.minSupplyRev == 0xFFFFFFFFu) ps.minSupply = cached;
            ps.minSupplyRev = rev;
        }
        active = cached;
    }
    w::BeginCard("##minsupply");
    w::BeginCardHeader("Minimum supply", "a floor for the supply level of every hex");
    w::CardHeaderRight();
    if (active > 0) w::Badge(Fmt("Active, level %d", active).c_str(), theme::Good());
    else w::Badge("Off", theme::TextMuted());
    w::EndCardHeader();

    std::string why;
    const bool sigOk = sigs::Ok("hexcell_off_supply");
    const bool allowed = sigOk && edits::Allowed(edits::kCatModifiers, edits::Rule::Host, 0, &why);
    w::BeginForm("##minsupform", w::ButtonW("Apply"));
    w::FormRow("Minimum level", "Minimum supply level on every hex (0-255). 0 turns it off.");
    w::SliderInt("##level", &ps.minSupply, 0, 255);
    w::FormAction();
    ImGui::BeginDisabled(!allowed || ps.minSupply == active);
    if (w::PrimaryButton("Apply", ImVec2(w::FormActionW(), 0))) {
        std::string err;
        const bool ok = edits::SetMinHexSupply(ps.minSupply, &err);
        Report(ok, err, ps.minSupply > 0 ? Fmt("Minimum supply set to %d", ps.minSupply) : std::string("Minimum supply turned off"));
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        if (!sigOk) ImGui::SetTooltip("Unavailable: the signature hexcell_off_supply did not resolve");
        else if (!allowed) ImGui::SetTooltip("%s", why.c_str());
        else if (ps.minSupply == active) ImGui::SetTooltip("This level is already active");
    }
    w::EndForm();
    w::VSpace(w::GapSm());
    w::Caption("Every hex of the map is raised to at least this level once per game hour, on every player's game. Lower values "
               "are never written. The exact meaning of the level is not fully confirmed.");
    w::EndCard();
}

void DrawMap() {
    PageState& ps = St();
    if (!ps.init) {
        ps.init = true;
        const int p = game::PlayerRegion();
        ps.region = game::RegionActive(p) ? p : 0;
    }
    const game::MapInfo mi = game::Map();
    if (mi.width <= 0 || mi.height <= 0) {
        w::EmptyState("No map loaded", "The hex map is not available yet. It appears once a scenario is running.");
        return;
    }
    StepMinimap(ps.mm, mi);
    if (ps.hasSel && (ps.selX >= mi.width || ps.selY >= mi.height)) ps.hasSel = false;
    int hx = 0, hy = 0;
    const bool hover = game::HoverHex(hx, hy);
    RefreshHex(ps.hov, hover, hx, hy);
    RefreshHex(ps.sel, ps.hasSel, ps.selX, ps.selY);

    DrawFacts(ps, mi);
    w::CardGap();
    DrawTool(ps, mi);
    w::CardGap();
    DrawMinimap(ps);
    w::CardGap();
    DrawDetails(ps);
    w::CardGap();
    DrawMinSupply(ps);
}

bool MapAvailable() { return game::InGame() && game::Caps().map; }

} // namespace

void RegisterMapPage() {
    RegisterPage(Page{"map", "Map", "World", "Terrain, territory, roads, facilities and supply", &DrawMap, &MapAvailable});
}

} // namespace sc::ui
