// Forces > Military (FEATURES_SPEC 2.5 and section 3, work package WP4).
//
//   Units           category tabs (All, Land, Air, Naval, Missiles, Facilities, Other) with counts, search,
//                   owner filter, only-damaged filter, optional grouping, every column sortable, multi-select
//                   (click, Ctrl-click, Shift-click, the drawn check box) plus the game's own selection.
//   Selected units  batch edits of the selection: health, efficiency, experience, morale, fuel and supply,
//                   panic, armour upgrade, owner (host), move to hex [experimental], destroy.
//   Unit modifiers  per-country switches kept in the replicated ModState (synced in multiplayer).
//   Spawn units     extended spawn: placement, reserve, veteran, full supply, experience, strength.
//   Reinforcements  refill, best-in-class reinforcements, decimate (host).
// The unit list is copied at most once per second (game::ForEachUnit takes the unit-list lock), so the
// table never touches game memory while drawing. Every change goes through edits:: (sync commands).
#include "ui/ui.h"
#include "core/core.h"
#include "game/game.h"
#include "game/edits.h"
#include "game/mods.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// Shared Game-page helpers (defined in page_game_overview.cpp).
namespace sc::ui::gp {
struct RegionRow {
    int         index = 0;
    uint16_t    cvp = 0;
    std::string name;
};
const std::vector<RegionRow>& Regions();
void ReportEdit(bool ok, const std::string& why, const std::string& what);
bool ContainsNoCase(std::string_view hay, const char* needle);
} // namespace sc::ui::gp

namespace sc::ui {
void RegisterMilitaryPage();

namespace {

using game::UnitCategory;
using game::UnitInfo;

constexpr int kCatCount = static_cast<int>(UnitCategory::Count);   // 6
constexpr int kTabAll = -1;
constexpr float kFill = 1e9f;   // UnitsSetField fuel / supply: "fill to the cap"

// ------------------------------------------------------------------ small helpers
std::string Fmt(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    return buf;
}

std::string UnitsWord(size_t n) { return n == 1 ? std::string("1 unit") : w::Number(static_cast<double>(n)) + " units"; }
std::string IdText(uint32_t id) { return std::to_string(id & 0x7FFFFFFFu); }

void ReportEdit(bool ok, const std::string& why, const std::string& what) { gp::ReportEdit(ok, why, what); }

// Tooltip on the previous item, also when it is disabled.
void Tip(const char* text) {
    if (text && *text && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort))
        ImGui::SetTooltip("%s", text);
}

// Muted one-line text cut to the width with "..." (full text in a tooltip).
void MutedFit(const std::string& text, float width) {
    if (ImGui::CalcTextSize(text.c_str()).x <= width) {
        w::Muted(text.c_str());
        return;
    }
    const float dots = ImGui::CalcTextSize("...").x;
    size_t n = text.size();
    while (n > 0 && ImGui::CalcTextSize(text.c_str(), text.c_str() + n).x + dots > width) --n;
    while (n > 0 && text[n - 1] == ' ') --n;
    w::Muted((text.substr(0, n) + "...").c_str());
    Tip(text.c_str());
}

// Country names by runtime index (rebuilt once per frame from the shared region cache).
const std::string& CountryName(int index) {
    static int frame = -2;
    static std::vector<std::string> names;
    static const std::string kNone = "-";
    if (frame != ImGui::GetFrameCount()) {
        frame = ImGui::GetFrameCount();
        names.clear();
        for (const gp::RegionRow& r : gp::Regions()) {
            if (r.index <= 0 || r.index > 4096) continue;
            if (static_cast<size_t>(r.index) >= names.size()) names.resize(static_cast<size_t>(r.index) + 1);
            names[static_cast<size_t>(r.index)] = r.name;
        }
    }
    if (index <= 0 || static_cast<size_t>(index) >= names.size() || names[static_cast<size_t>(index)].empty()) return kNone;
    return names[static_cast<size_t>(index)];
}

std::string CountryLabel(int index) {
    std::string s = CountryName(index);
    if (index > 0 && index == game::PlayerRegion()) s += " (you)";
    return s;
}

// ------------------------------------------------------------------ design and class names (per scenario)
struct DesignEntry {
    int              id = 0;
    std::string      name;
    std::string      label;   // "Name (Class)"
    game::DesignInfo info;
};
struct DesignCache {
    int                                  frame = -1;
    uintptr_t                            base = 0;
    int                                  maxId = -1;
    double                               builtAt = -1.0;
    bool                                 listBuilt = false;
    std::unordered_map<int, std::string> names;
    std::unordered_map<int, std::string> classes;
    std::vector<DesignEntry>             spawnable;   // buildable combat designs, sorted by name
};
DesignCache& Designs() {
    static DesignCache c;
    const int frame = ImGui::GetFrameCount();
    if (c.frame == frame) return c;
    c.frame = frame;
    const uint64_t slot = sigs::Get("design_table");
    const uintptr_t base = slot ? mem::ReadOr<uintptr_t>(static_cast<uintptr_t>(slot), 0) : 0;
    const int maxId = std::clamp(game::DesignMaxId(), 0, 0x55EF);
    const bool emptyRetry = c.listBuilt && c.spawnable.empty() && NowSeconds() - c.builtAt > 5.0;
    if (base != c.base || maxId != c.maxId || emptyRetry) {
        c.base = base;
        c.maxId = maxId;
        c.names.clear();
        c.classes.clear();
        c.spawnable.clear();
        c.listBuilt = false;
    }
    return c;
}

const std::string& DesignName(int id) {
    DesignCache& c = Designs();
    auto it = c.names.find(id);
    if (it != c.names.end()) return it->second;
    std::string n = game::DesignName(id);
    if (n.empty()) n = "Design " + std::to_string(id);
    return c.names.emplace(id, std::move(n)).first->second;
}

const std::string& ClassName(int cls) {
    DesignCache& c = Designs();
    auto it = c.classes.find(cls);
    if (it != c.classes.end()) return it->second;
    std::string n = cls == 0xFF ? std::string("-") : game::UnitClassName(cls);
    if (n.empty()) n = "Class " + std::to_string(cls);
    return c.classes.emplace(cls, std::move(n)).first->second;
}

const std::vector<DesignEntry>& SpawnableDesigns() {
    DesignCache& c = Designs();
    if (c.listBuilt) return c.spawnable;
    c.listBuilt = true;
    c.builtAt = NowSeconds();
    for (int id = 1; id <= c.maxId; ++id) {
        game::DesignInfo d;
        if (!game::ReadDesign(id, d) || d.facility || d.noBuild) continue;
        DesignEntry e;
        e.id = id;
        e.name = d.name.empty() ? "Design " + std::to_string(id) : d.name;
        e.label = e.name + " (" + ClassName(d.cls) + ")";
        e.info = d;
        c.spawnable.push_back(std::move(e));
    }
    std::sort(c.spawnable.begin(), c.spawnable.end(), [](const DesignEntry& a, const DesignEntry& b) {
        const int cmp = _stricmp(a.name.c_str(), b.name.c_str());
        return cmp != 0 ? cmp < 0 : a.id < b.id;
    });
    return c.spawnable;
}

const DesignEntry* FindSpawnable(int id) {
    for (const DesignEntry& e : SpawnableDesigns())
        if (e.id == id) return &e;
    return nullptr;
}

// ------------------------------------------------------------------ pickers (kit combos with search)
float ListHeight(size_t rows) { return std::min(static_cast<float>(rows) * w::Px(28) + w::Px(4), w::Px(280)); }

// Country picker. allLabel != nullptr adds index 0 ("All countries"). Width: SetNextItemWidth / available.
bool CountryCombo(const char* id, int* region, const char* allLabel) {
    static char filter[64] = {};
    const float width = ImGui::CalcItemWidth();
    const std::string preview = (*region == 0 && allLabel) ? std::string(allLabel) : CountryLabel(*region);
    bool changed = false;
    ImGui::SetNextWindowSizeConstraints(ImVec2(std::max(width, w::Px(260)), 0.0f), ImVec2(FLT_MAX, FLT_MAX));
    if (w::BeginCombo(id, preview.c_str(), ImGuiComboFlags_HeightLargest)) {
        if (ImGui::IsWindowAppearing()) {
            filter[0] = '\0';
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(-FLT_MIN);
        w::SearchBox("##find", filter, sizeof filter, "Search countries");
        std::vector<const gp::RegionRow*> rows;
        for (const gp::RegionRow& r : gp::Regions())
            if (gp::ContainsNoCase(r.name, filter)) rows.push_back(&r);
        const bool showAll = allLabel && filter[0] == '\0';
        const size_t n = rows.size() + (showAll ? 1 : 0);
        if (ImGui::BeginChild("##list", ImVec2(0.0f, ListHeight(std::max<size_t>(n, 1))))) {
            if (n == 0) w::Muted("No country matches.");
            ImGuiListClipper clip;
            clip.Begin(static_cast<int>(n), w::Px(28));
            while (clip.Step()) {
                for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
                    const int idx = showAll ? (i == 0 ? 0 : rows[static_cast<size_t>(i - 1)]->index) : rows[static_cast<size_t>(i)]->index;
                    ImGui::PushID(idx);
                    const std::string label = idx == 0 ? std::string(allLabel) : CountryLabel(idx);
                    if (w::ComboItem(label.c_str(), *region == idx)) {
                        changed = *region != idx;
                        *region = idx;
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::PopID();
                }
            }
        }
        ImGui::EndChild();
        w::EndCombo();
    }
    return changed;
}

// Design picker for the spawn card (buildable, non-facility designs).
bool DesignCombo(const char* id, int* design) {
    static char filter[64] = {};
    const float width = ImGui::CalcItemWidth();
    const DesignEntry* cur = *design > 0 ? FindSpawnable(*design) : nullptr;
    const std::string preview = cur ? cur->label : std::string("Choose a design");
    bool changed = false;
    ImGui::SetNextWindowSizeConstraints(ImVec2(std::max(width, w::Px(320)), 0.0f), ImVec2(FLT_MAX, FLT_MAX));
    if (w::BeginCombo(id, preview.c_str(), ImGuiComboFlags_HeightLargest)) {
        if (ImGui::IsWindowAppearing()) {
            filter[0] = '\0';
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(-FLT_MIN);
        w::SearchBox("##find", filter, sizeof filter, "Search designs, classes or ids");
        const std::vector<DesignEntry>& all = SpawnableDesigns();
        std::vector<const DesignEntry*> rows;
        for (const DesignEntry& e : all)
            if (gp::ContainsNoCase(e.label, filter) || std::to_string(e.id) == filter) rows.push_back(&e);
        if (ImGui::BeginChild("##list", ImVec2(0.0f, ListHeight(std::max<size_t>(rows.size(), 1))))) {
            if (rows.empty()) w::Muted(all.empty() ? "No unit designs are loaded." : "No design matches.");
            ImGuiListClipper clip;
            clip.Begin(static_cast<int>(rows.size()), w::Px(28));
            while (clip.Step()) {
                for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
                    const DesignEntry& e = *rows[static_cast<size_t>(i)];
                    ImGui::PushID(e.id);
                    if (w::ComboItem(e.label.c_str(), e.id == *design)) {
                        changed = *design != e.id;
                        *design = e.id;
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::PopID();
                }
            }
        }
        ImGui::EndChild();
        w::EndCombo();
    }
    return changed;
}

// ------------------------------------------------------------------ page state
enum Col : int {
    kColSel = 0, kColCat, kColDesign, kColClass, kColOwner, kColStatus, kColHex,
    kColHealth, kColFuel, kColSupply, kColEff, kColExp, kColMorale, kCols
};

struct ColumnDef {
    const char* label;
    float       weight;     // stretch weight; doubles as the minimum width (logical px) used for hiding
    w::Align    align;
    int         hidePriority;   // 0 never hidden, higher = hidden earlier
    const char* tip;
};
const ColumnDef kColumns[kCols] = {
    {"##sel", 0.0f, w::Align::Left, 0, nullptr},
    {"Category", 80.0f, w::Align::Left, 1, nullptr},
    {"Design", 160.0f, w::Align::Left, 0, nullptr},
    {"Class", 104.0f, w::Align::Left, 2, nullptr},
    {"Owner", 104.0f, w::Align::Left, 0, nullptr},
    {"Status", 80.0f, w::Align::Left, 7, "Active, Reserve, Building (under construction or reinforcing) or Embarked (carried by a transport)"},
    {"Location", 84.0f, w::Align::Right, 4, "Hex x, y on the map"},
    {"Health", 60.0f, w::Align::Right, 0, "Strength as a share of the unit's maximum strength"},
    {"Fuel", 60.0f, w::Align::Right, 3, nullptr},
    {"Supply", 64.0f, w::Align::Right, 5, nullptr},
    {"Eff.", 56.0f, w::Align::Right, 9, "Efficiency (120% is the maximum)"},
    {"Exp.", 52.0f, w::Align::Right, 8, "Experience (0 to 5)"},
    {"Morale", 64.0f, w::Align::Right, 6, nullptr},
};

struct PageState {
    bool   init = false;
    double at = -1.0;
    std::vector<UnitInfo>                  units;
    std::unordered_map<uint32_t, size_t>   byId;
    int    totals[kCatCount] = {};         // unfiltered count per category
    int    counts[kCatCount] = {};         // count per category after search / owner / damaged filters
    int    countAll = 0;

    std::vector<int> view;                 // >= 0 unit index, < 0 group header -(category + 1)
    bool   viewDirty = true;
    int    tab = kTabAll;                  // kTabAll or a UnitCategory value
    char   search[96] = {};
    int    owner = 0;                      // 0 = all countries
    bool   onlyDamaged = false;
    bool   group = true;
    bool   collapsed[kCatCount] = {};
    int    sortCol = kColClass;
    bool   sortAsc = true;

    std::unordered_set<uint32_t> sel;
    uint32_t focus = 0;
    int      anchor = -1;                  // view row of the last plain / ctrl click (shift ranges)

    // batch edit drafts
    uint32_t draftFor = 0;
    float health = 100.0f, eff = 100.0f, exp = 1.0f, morale = 100.0f;
    int   armour = 0, panic = 0, fill = 0, newOwner = 0;
    int   moveX = 0, moveY = 0;

    // modifiers
    int      modRegion = 0;
    uint32_t pendingMask = 0, pendingValue = 0, pendingRev = 0;
    int      pendingRegion = 0;
    double   pendingAt = -1.0;

    // spawn
    int   spawnDesign = 0, spawnRegion = 0, spawnCount = 1, placement = 0, spawnX = 0, spawnY = 0;
    bool  reserve = false, veteran = false, fullSupply = true, setExp = false;
    float spawnExp = 1.0f, spawnStr = 100.0f;

    // reinforcements
    int forceRegion = 0, perClass = 2, decMode = 0, decPct = 25;
};

PageState& St() {
    static PageState s;
    return s;
}

const UnitInfo* Find(const PageState& ps, uint32_t id) {
    auto it = ps.byId.find(id);
    return it == ps.byId.end() ? nullptr : &ps.units[it->second];
}

float HealthFrac(const UnitInfo& u) { return u.maxStrength > 0.0f ? u.strength / u.maxStrength : 1.0f; }
bool Damaged(const UnitInfo& u) { return u.maxStrength > 0.0f && u.strength < u.maxStrength * 0.999f; }
int StatusRank(const UnitInfo& u) { return u.inTransport ? 3 : u.building ? 2 : u.reserve ? 1 : 0; }
const char* StatusText(const UnitInfo& u) {
    static const char* const k[] = {"Active", "Reserve", "Building", "Embarked"};
    return k[StatusRank(u)];
}

void Refresh(PageState& ps, bool force) {
    const double now = NowSeconds();
    if (!force && ps.at >= 0.0 && now - ps.at < 1.0) return;
    ps.at = now;
    ps.units.clear();
    ps.units.reserve(static_cast<size_t>(std::max(0, game::UnitCount())) + 16);
    game::ForEachUnit([&](const UnitInfo& u) {
        ps.units.push_back(u);
        return true;
    });
    ps.byId.clear();
    ps.byId.reserve(ps.units.size() * 2);
    for (int& t : ps.totals) t = 0;
    for (size_t i = 0; i < ps.units.size(); ++i) {
        ps.byId[ps.units[i].id] = i;
        const int c = static_cast<int>(ps.units[i].category);
        if (c >= 0 && c < kCatCount) ++ps.totals[c];
    }
    // Units that died leave the selection.
    for (auto it = ps.sel.begin(); it != ps.sel.end();) it = ps.byId.count(*it) ? std::next(it) : ps.sel.erase(it);
    if (ps.focus && !ps.byId.count(ps.focus)) ps.focus = 0;
    ps.viewDirty = true;
}

int Cmp3(double a, double b) { return a < b ? -1 : a > b ? 1 : 0; }

int Compare(const UnitInfo& a, const UnitInfo& b, int col) {
    switch (col) {
    case kColCat: return Cmp3(static_cast<int>(a.category), static_cast<int>(b.category));
    case kColDesign: return _stricmp(DesignName(a.design).c_str(), DesignName(b.design).c_str());
    case kColClass: {
        const int c = Cmp3(static_cast<int>(a.category), static_cast<int>(b.category));
        return c != 0 ? c : Cmp3(a.cls, b.cls);
    }
    case kColOwner: return _stricmp(CountryName(a.owner).c_str(), CountryName(b.owner).c_str());
    case kColStatus: return Cmp3(StatusRank(a), StatusRank(b));
    case kColHex: return a.y != b.y ? Cmp3(a.y, b.y) : Cmp3(a.x, b.x);
    case kColHealth: return Cmp3(HealthFrac(a), HealthFrac(b));
    case kColFuel: return Cmp3(a.fuel, b.fuel);
    case kColSupply: return Cmp3(a.supply, b.supply);
    case kColEff: return Cmp3(a.efficiency, b.efficiency);
    case kColExp: return Cmp3(a.experience, b.experience);
    case kColMorale: return Cmp3(a.morale, b.morale);
    default: return 0;
    }
}

bool PassesFilters(const PageState& ps, const UnitInfo& u) {
    if (ps.owner > 0 && u.owner != ps.owner) return false;
    if (ps.onlyDamaged && !Damaged(u)) return false;
    if (ps.search[0]) {
        if (!gp::ContainsNoCase(DesignName(u.design), ps.search) && !gp::ContainsNoCase(ClassName(u.cls), ps.search) &&
            IdText(u.id).find(ps.search) == std::string::npos)
            return false;
    }
    return true;
}

void BuildView(PageState& ps) {
    ps.view.clear();
    for (int& c : ps.counts) c = 0;
    ps.countAll = 0;
    std::vector<int> rows;
    for (size_t i = 0; i < ps.units.size(); ++i) {
        const UnitInfo& u = ps.units[i];
        if (!PassesFilters(ps, u)) continue;
        const int c = static_cast<int>(u.category);
        if (c >= 0 && c < kCatCount) ++ps.counts[c];
        ++ps.countAll;
        if (ps.tab != kTabAll && c != ps.tab) continue;
        rows.push_back(static_cast<int>(i));
    }
    // Primary key from the table header, then the section 3 order: category, class, design, strength
    // (descending), id.
    const int col = ps.sortCol;
    const bool asc = ps.sortAsc;
    std::stable_sort(rows.begin(), rows.end(), [&](int ia, int ib) {
        const UnitInfo& a = ps.units[static_cast<size_t>(ia)];
        const UnitInfo& b = ps.units[static_cast<size_t>(ib)];
        int c = Compare(a, b, col);
        if (c != 0) return asc ? c < 0 : c > 0;
        if ((c = Compare(a, b, kColClass)) != 0) return c < 0;
        if ((c = Compare(a, b, kColDesign)) != 0) return c < 0;
        if (a.strength != b.strength) return a.strength > b.strength;
        return a.id < b.id;
    });
    if (ps.group && ps.tab == kTabAll) {
        for (int cat = 0; cat < kCatCount; ++cat) {
            if (ps.counts[cat] == 0) continue;
            ps.view.push_back(-(cat + 1));
            if (ps.collapsed[cat]) continue;
            for (int i : rows)
                if (static_cast<int>(ps.units[static_cast<size_t>(i)].category) == cat) ps.view.push_back(i);
        }
    } else {
        ps.view = std::move(rows);
    }
}

std::vector<uint32_t> SelectedIds(const PageState& ps) {
    std::vector<uint32_t> ids(ps.sel.begin(), ps.sel.end());
    std::sort(ids.begin(), ids.end());
    return ids;
}

// ------------------------------------------------------------------ units card
void DrawTabs(PageState& ps) {
    // Fixed tabs (spec 2.5 M1); Other appears only when the scenario has such units.
    std::vector<int> tabs = {kTabAll, static_cast<int>(UnitCategory::Land), static_cast<int>(UnitCategory::Air),
                             static_cast<int>(UnitCategory::Naval), static_cast<int>(UnitCategory::Missile),
                             static_cast<int>(UnitCategory::Facility)};
    if (ps.totals[static_cast<int>(UnitCategory::Other)] > 0) tabs.push_back(static_cast<int>(UnitCategory::Other));
    std::vector<std::string> labels;
    int current = 0;
    for (size_t i = 0; i < tabs.size(); ++i) {
        const int t = tabs[i];
        const int n = t == kTabAll ? ps.countAll : ps.counts[t];
        const char* name = t == kTabAll ? "All" : game::UnitCategoryName(static_cast<UnitCategory>(t));
        labels.push_back(Fmt("%s %s", name, w::Number(n).c_str()));
        if (t == ps.tab) current = static_cast<int>(i);
    }
    if (std::find(tabs.begin(), tabs.end(), ps.tab) == tabs.end()) {
        ps.tab = kTabAll;
        current = 0;
        ps.viewDirty = true;
    }
    std::vector<const char*> ptrs;
    for (const std::string& s : labels) ptrs.push_back(s.c_str());
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
    if (w::Segmented("##tabs", &current, ptrs.data(), static_cast<int>(ptrs.size()))) {
        ps.tab = tabs[static_cast<size_t>(current)];
        ps.viewDirty = true;
        ps.anchor = -1;
    }
}

void DrawFilters(PageState& ps) {
    const float avail = ImGui::GetContentRegionAvail().x;
    const float gap = w::GapSm();
    const float ownerW = w::Px(220);
    const bool groupable = ps.tab == kTabAll;
    const float togglesW = w::ToggleW("Only damaged") + (groupable ? gap + w::ToggleW("Group by category") : 0.0f);
    const float oneRowSearch = avail - ownerW - togglesW - gap * 2.0f - w::Gap();
    const bool oneRow = oneRowSearch >= w::Px(200);
    ImGui::SetNextItemWidth(oneRow ? oneRowSearch : avail);
    if (w::SearchBox("##unitsearch", ps.search, sizeof ps.search, "Search design, class or unit id")) ps.viewDirty = true;
    if (oneRow) w::SameRow();
    else w::VSpace(gap);
    ImGui::SetNextItemWidth(oneRow ? ownerW : std::min(ownerW, avail - togglesW - w::Gap()));
    if (CountryCombo("##owner", &ps.owner, "All countries")) ps.viewDirty = true;
    ImGui::SameLine(0.0f, w::Gap());
    if (w::Toggle("Only damaged", &ps.onlyDamaged)) ps.viewDirty = true;
    if (groupable) {
        w::SameRow();
        if (w::Toggle("Group by category", &ps.group)) ps.viewDirty = true;
    }
}

// Check box drawn into the selection column (kit look: 16 px, radius 4, accent when on).
void DrawCheck(ImVec2 center, bool on, bool hover) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float h = w::Px(8);
    const ImVec2 a(std::round(center.x - h), std::round(center.y - h)), b(a.x + h * 2.0f, a.y + h * 2.0f);
    if (on) {
        dl->AddRectFilled(a, b, ImGui::GetColorU32(theme::Accent()), w::RadiusSm());
        w::DrawIcon(dl, w::Icon::Check, ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), ImGui::GetColorU32(theme::Bg()), h * 2.0f);
    } else {
        dl->AddRect(a, b, ImGui::GetColorU32(hover ? theme::Text() : theme::TextMuted()), w::RadiusSm(), 0, std::max(1.0f, w::Px(1)));
    }
}

void ClickRow(PageState& ps, int row, uint32_t id, bool onCheck) {
    const ImGuiIO& io = ImGui::GetIO();
    if (io.KeyShift && ps.anchor >= 0 && ps.anchor < static_cast<int>(ps.view.size())) {
        const int lo = std::min(ps.anchor, row), hi = std::max(ps.anchor, row);
        if (!io.KeyCtrl) ps.sel.clear();
        for (int r = lo; r <= hi; ++r)
            if (ps.view[static_cast<size_t>(r)] >= 0) ps.sel.insert(ps.units[static_cast<size_t>(ps.view[static_cast<size_t>(r)])].id);
    } else if (io.KeyCtrl || onCheck) {
        if (!ps.sel.erase(id)) ps.sel.insert(id);
        ps.anchor = row;
    } else {
        ps.sel.clear();
        ps.sel.insert(id);
        ps.anchor = row;
    }
    ps.focus = ps.sel.count(id) ? id : (ps.sel.empty() ? 0 : ps.focus);
}

void DrawUnitRow(PageState& ps, int row, const UnitInfo& u, int player) {
    w::TableRow();
    ImGui::PushID(static_cast<int>(u.id));
    ImGui::TableNextColumn();
    const bool selected = ps.sel.count(u.id) != 0;
    const ImVec2 cell = ImGui::GetCursorScreenPos();
    const float lineH = w::Px(20);
    const float colW = ImGui::GetContentRegionAvail().x;
    // Row-wide selectable; its label (the unit id) is drawn transparent, the columns draw the content.
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0, 0, 0, 0));
    const std::string idt = IdText(u.id);
    const bool clicked = ImGui::Selectable(idt.c_str(), selected, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap,
                                           ImVec2(0.0f, lineH));
    ImGui::PopStyleColor();
    const bool rowHover = ImGui::IsItemHovered();
    const ImVec2 center(cell.x + colW * 0.5f, cell.y + lineH * 0.5f);
    const bool onCheck = ImGui::IsMouseHoveringRect(ImVec2(cell.x - w::Px(8), cell.y - w::Px(4)), ImVec2(cell.x + colW + w::Px(8), cell.y + lineH + w::Px(4)));
    if (clicked) ClickRow(ps, row, u.id, onCheck);
    DrawCheck(center, ps.sel.count(u.id) != 0, rowHover && onCheck);
    if (rowHover && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        ps.sel.clear();
        ps.sel.insert(u.id);
        ps.focus = u.id;
    }

    char buf[64];
    if (ImGui::TableNextColumn()) w::CellText(game::UnitCategoryName(u.category), theme::TextMuted());
    if (ImGui::TableNextColumn()) w::CellText(DesignName(u.design).c_str());
    if (ImGui::TableNextColumn()) w::CellText(ClassName(u.cls).c_str(), theme::TextMuted());
    if (ImGui::TableNextColumn()) w::CellText(CountryName(u.owner).c_str(), u.owner == player ? theme::Accent() : theme::Text());
    if (ImGui::TableNextColumn()) w::CellText(StatusText(u), StatusRank(u) == 0 ? theme::TextMuted() : theme::Info());
    if (ImGui::TableNextColumn()) {
        std::snprintf(buf, sizeof buf, "%d, %d", u.x, u.y);
        w::CellMono(buf, theme::TextMuted());
    }
    if (ImGui::TableNextColumn()) {
        const float f = HealthFrac(u);
        w::CellMono(w::Percent(f).c_str(), f < 0.5f ? theme::Bad() : f < 0.9f ? theme::Warn() : theme::Text());
    }
    if (ImGui::TableNextColumn()) w::CellMono(u.facility ? "-" : w::Number(u.fuel).c_str(), !u.facility && u.fuel <= 0.0f ? theme::Warn() : theme::Text());
    if (ImGui::TableNextColumn()) w::CellMono(w::Number(u.supply).c_str(), u.supply <= 0.0f ? theme::Warn() : theme::Text());
    if (ImGui::TableNextColumn()) w::CellMono(w::Percent(u.efficiency).c_str());
    if (ImGui::TableNextColumn()) w::CellMono(w::Fixed(u.experience, 2).c_str());
    if (ImGui::TableNextColumn()) w::CellMono(w::Percent(u.morale).c_str(), u.morale < 0.4f ? theme::Bad() : theme::Text());
    ImGui::PopID();
}

void DrawGroupRow(PageState& ps, int cat) {
    w::TableRow();
    ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, ImGui::GetColorU32(theme::Surface2()));
    ImGui::PushID(1000 + cat);
    ImGui::TableNextColumn();
    const ImVec2 cell = ImGui::GetCursorScreenPos();
    const float lineH = w::Px(20);
    const float colW = ImGui::GetContentRegionAvail().x;
    if (ImGui::Selectable("##group", false, ImGuiSelectableFlags_SpanAllColumns, ImVec2(0.0f, lineH))) {
        ps.collapsed[cat] = !ps.collapsed[cat];
        ps.viewDirty = true;
    }
    const bool hov = ImGui::IsItemHovered();
    w::DrawIcon(ImGui::GetWindowDrawList(), ps.collapsed[cat] ? w::Icon::ChevronRight : w::Icon::ChevronDown,
                ImVec2(cell.x + colW * 0.5f, cell.y + lineH * 0.5f), ImGui::GetColorU32(hov ? theme::Text() : theme::TextMuted()));
    // Category name in its own column; when that column is hidden (narrow window) it joins the count.
    const char* name = game::UnitCategoryName(static_cast<UnitCategory>(cat));
    const bool catShown = (ImGui::TableGetColumnFlags(kColCat) & ImGuiTableColumnFlags_IsEnabled) != 0;
    if (ImGui::TableNextColumn()) {
        ImGui::PushFont(theme::F().bodyBold);
        w::CellText(name);
        ImGui::PopFont();
    }
    if (ImGui::TableNextColumn()) {
        const std::string count = UnitsWord(static_cast<size_t>(ps.counts[cat]));
        w::CellText(catShown ? count.c_str() : (std::string(name) + ": " + count).c_str(), theme::TextMuted());
    }
    ImGui::PopID();
}

void DrawTable(PageState& ps) {
    // Columns that do not fit are hidden, least important first (Eff., Exp., Status, ...).
    const float avail = ImGui::GetContentRegionAvail().x;
    bool enabled[kCols];
    float need = w::Px(16) + w::Px(16);   // selection column + its padding
    for (int c = 1; c < kCols; ++c) {
        enabled[c] = !(c == kColCat && ps.tab != kTabAll);
        if (enabled[c]) need += w::Px(kColumns[c].weight);
    }
    for (int prio = 9; prio >= 1 && need > avail; --prio)
        for (int c = 1; c < kCols; ++c)
            if (enabled[c] && kColumns[c].hidePriority == prio) {
                enabled[c] = false;
                need -= w::Px(kColumns[c].weight);
            }
    enabled[kColSel] = true;

    const float rowH = w::Px(28);
    const int visibleRows = std::clamp(static_cast<int>(ps.view.size()), 4, 12);
    const float height = rowH * static_cast<float>(visibleRows + 1) + w::Px(2);
    const ImGuiTableFlags flags = ImGuiTableFlags_Sortable | ImGuiTableFlags_Hideable | ImGuiTableFlags_BordersOuterH;
    if (!w::BeginTable("##units", kCols, flags, height, true)) return;
    // Column index == Col value (sort specs report ColumnIndex).
    for (int c = 0; c < kCols; ++c) {
        ImGuiTableColumnFlags cf = c == kColSel ? (ImGuiTableColumnFlags_NoSort | ImGuiTableColumnFlags_NoHide) : 0;
        if (c == kColClass) cf |= ImGuiTableColumnFlags_DefaultSort;
        if (c >= kColHealth) cf |= ImGuiTableColumnFlags_PreferSortDescending;
        if (kColumns[c].hidePriority == 0) cf |= ImGuiTableColumnFlags_NoHide;
        if (c == kColSel) w::TableColumn(kColumns[c].label, w::Px(16), kColumns[c].align, cf);
        else w::TableColumn(kColumns[c].label, -kColumns[c].weight, kColumns[c].align, cf);
    }
    for (int c = 0; c < kCols; ++c) ImGui::TableSetColumnEnabled(c, enabled[c]);
    w::TableHeaders();
    // Header tooltips for abbreviated columns.
    for (int c = 0; c < kCols; ++c) {
        if (!kColumns[c].tip || !enabled[c]) continue;
        if (ImGui::TableGetColumnFlags(c) & ImGuiTableColumnFlags_IsHovered) {
            if (ImGui::TableGetHoveredRow() == 0) ImGui::SetTooltip("%s", kColumns[c].tip);
        }
    }

    if (ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs()) {
        if (specs->SpecsDirty) {
            if (specs->SpecsCount > 0) {
                ps.sortCol = static_cast<int>(specs->Specs[0].ColumnIndex);
                ps.sortAsc = specs->Specs[0].SortDirection != ImGuiSortDirection_Descending;
            }
            specs->SpecsDirty = false;
            ps.viewDirty = true;
        }
    }
    if (ps.viewDirty) {
        BuildView(ps);
        ps.viewDirty = false;
    }

    const int player = game::PlayerRegion();
    ImGuiListClipper clip;
    clip.Begin(static_cast<int>(ps.view.size()), rowH);
    while (clip.Step()) {
        for (int r = clip.DisplayStart; r < clip.DisplayEnd; ++r) {
            const int v = ps.view[static_cast<size_t>(r)];
            if (v < 0) DrawGroupRow(ps, -v - 1);
            else DrawUnitRow(ps, r, ps.units[static_cast<size_t>(v)], player);
        }
    }
    w::EndTable();
}

void DrawUnitsCard(PageState& ps) {
    w::BeginCard("##units_card");
    const std::string hint = UnitsWord(ps.units.size()) + " in the game, refreshed every second";
    w::CardHeader("Units", hint.c_str());
    if (ps.viewDirty) {
        BuildView(ps);   // counts for the tab labels
        ps.viewDirty = false;
    }
    DrawTabs(ps);
    w::VSpace(w::GapSm());
    DrawFilters(ps);
    w::VSpace(w::GapSm());
    if (ps.units.empty()) {
        w::EmptyState("No units yet", "The list fills once a scenario with units is loaded.");
    } else if (ps.view.empty()) {
        w::EmptyState("No unit matches", "Change the search, the owner or the category.");
    } else {
        DrawTable(ps);
        w::VSpace(w::GapSm());
        size_t shown = 0;
        for (int v : ps.view) shown += v >= 0 ? 1 : 0;
        const std::string foot = w::Number(static_cast<double>(shown)) + " shown. Click a row to select it, Ctrl-click to add or "
                                 "remove one, Shift-click to select a range.";
        w::Caption(foot.c_str());
    }
    w::EndCard();
}

// ------------------------------------------------------------------ selected units card
struct SelectionInfo {
    std::vector<uint32_t> ids;
    std::vector<int>      owners;          // distinct owners
    int                   byCat[kCatCount] = {};
    int                   hidden = 0;      // selected but filtered out of the table
    int                   facilities = 0;
    bool                  allowed = true;  // Allowed(Military, Own) for every owner
    std::string           why;
};

SelectionInfo Summarize(const PageState& ps) {
    SelectionInfo s;
    s.ids = SelectedIds(ps);
    std::unordered_set<uint32_t> visible;
    for (int v : ps.view)
        if (v >= 0) visible.insert(ps.units[static_cast<size_t>(v)].id);
    for (uint32_t id : s.ids) {
        const UnitInfo* u = Find(ps, id);
        if (!u) continue;
        if (std::find(s.owners.begin(), s.owners.end(), u->owner) == s.owners.end()) s.owners.push_back(u->owner);
        ++s.byCat[static_cast<int>(u->category)];
        if (u->facility) ++s.facilities;
        if (!visible.count(id)) ++s.hidden;
    }
    for (int o : s.owners)
        if (!edits::Allowed(edits::kCatMilitary, edits::Rule::Own, o, &s.why)) {
            s.allowed = false;
            break;
        }
    return s;
}

void LoadDrafts(PageState& ps, const UnitInfo& u) {
    ps.draftFor = u.id;
    ps.health = std::round(HealthFrac(u) * 100.0f);
    ps.eff = std::round(u.efficiency * 100.0f);
    ps.exp = std::round(u.experience * 100.0f) / 100.0f;
    ps.morale = std::round(std::min(u.morale, 1.0f) * 100.0f);
    ps.moveX = u.x;
    ps.moveY = u.y;
    if (ps.newOwner == 0) ps.newOwner = u.owner;
}

void SendField(int kind, float value, const std::vector<uint32_t>& ids, const std::string& what) {
    std::string why;
    const bool ok = edits::UnitsSetField(kind, value, ids, &why);
    ReportEdit(ok, why, what);
}

// Health is a share of each unit's own maximum: one command per distinct maximum strength.
void SendHealth(const PageState& ps, const std::vector<uint32_t>& ids, float pct) {
    std::map<long, std::pair<float, std::vector<uint32_t>>> groups;
    for (uint32_t id : ids) {
        const UnitInfo* u = Find(ps, id);
        if (!u || u->maxStrength <= 0.0f) continue;
        auto& g = groups[std::lround(u->maxStrength * 1000.0f)];
        g.first = u->maxStrength;
        g.second.push_back(id);
    }
    bool ok = !groups.empty();
    std::string why = groups.empty() ? "none of the selected units has a maximum strength" : "";
    for (auto& [key, g] : groups) {
        (void)key;
        if (!edits::UnitsSetField(edits::kUnitHealth, g.first * pct / 100.0f, g.second, &why)) {
            ok = false;
            break;
        }
    }
    ReportEdit(ok, why, "Health of " + UnitsWord(ids.size()) + " set to " + w::Number(pct) + "%");
}

void DrawSelectionCard(PageState& ps) {
    const SelectionInfo s = Summarize(ps);
    const size_t n = s.ids.size();
    w::BeginCard("##selection_card");
    std::string hint = n == 0 ? std::string("nothing selected") : UnitsWord(n) + " selected";
    if (s.hidden > 0) hint += ", " + w::Number(s.hidden) + " hidden by the filters";
    w::CardHeader("Selected units", hint.c_str());

    w::BeginButtonRow(4);
    if (w::RowButton("Select shown")) {
        ps.sel.clear();
        for (int v : ps.view)
            if (v >= 0) ps.sel.insert(ps.units[static_cast<size_t>(v)].id);
        ps.focus = ps.sel.empty() ? 0 : ps.focus;
    }
    Tip("Select every unit in the table (respects the tab and the filters)");
    ImGui::BeginDisabled(n == 0);
    if (w::RowButton("Clear")) {
        ps.sel.clear();
        ps.focus = 0;
    }
    ImGui::EndDisabled();
    if (w::RowButton("Game selection")) {
        const edits::UnitIds ids = edits::GameSelectedUnits();
        ps.sel.clear();
        for (uint32_t id : ids)
            if (ps.byId.count(id)) ps.sel.insert(id);
        ps.focus = ps.sel.empty() ? 0 : *std::min_element(ps.sel.begin(), ps.sel.end());
        if (ps.sel.empty()) Toast(ToastKind::Info, "No units are selected in the game");
    }
    Tip("Use the units selected in the game itself");
    int hx = 0, hy = 0;
    const bool hover = game::HoverHex(hx, hy);
    ImGui::BeginDisabled(!hover);
    if (w::RowButton("Hovered hex")) {
        ps.sel.clear();
        for (const UnitInfo& u : ps.units)
            if (u.x == hx && u.y == hy) ps.sel.insert(u.id);
        ps.focus = ps.sel.empty() ? 0 : *std::min_element(ps.sel.begin(), ps.sel.end());
        if (ps.sel.empty()) Toast(ToastKind::Info, "No units on hex %d, %d", hx, hy);
    }
    ImGui::EndDisabled();
    Tip(hover ? Fmt("Select the units on the hex under the game's mouse cursor (%d, %d)", hx, hy).c_str()
              : "Move the mouse over the game map first");
    w::EndButtonRow();
    w::VSpace(w::Gap());

    if (n == 0) {
        w::Caption("Select units in the table above, or take the game's own selection. Edits apply to every selected unit.");
        w::EndCard();
        return;
    }

    // Focus unit: the drafts start from its values.
    if (!ps.focus || !ps.sel.count(ps.focus)) ps.focus = s.ids.front();
    const UnitInfo* fu = Find(ps, ps.focus);
    if (fu && ps.draftFor != fu->id) LoadDrafts(ps, *fu);

    // Summary line.
    if (n == 1 && fu) {
        ImGui::PushFont(theme::F().bodyBold);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(DesignName(fu->design).c_str());
        ImGui::PopFont();
        w::SameRow();
        w::Badge(CountryName(fu->owner).c_str(), fu->owner == game::PlayerRegion() ? theme::Accent() : theme::Info());
        w::SameRow();
        const std::string line = Fmt("%s, %s, hex %d, %d, unit %s, %s", game::UnitCategoryName(fu->category), ClassName(fu->cls).c_str(),
                                     fu->x, fu->y, IdText(fu->id).c_str(), StatusText(*fu));
        MutedFit(line, ImGui::GetContentRegionAvail().x);
    } else {
        std::string parts;
        for (int c = 0; c < kCatCount; ++c) {
            if (!s.byCat[c]) continue;
            if (!parts.empty()) parts += ", ";
            parts += w::Number(s.byCat[c]) + " " + game::UnitCategoryName(static_cast<UnitCategory>(c));
        }
        const std::string line = UnitsWord(n) + " of " + (s.owners.size() == 1 ? CountryName(s.owners.front()) : w::Number(static_cast<double>(s.owners.size())) + " countries") + ": " + parts;
        ImGui::AlignTextToFramePadding();
        MutedFit(line, ImGui::GetContentRegionAvail().x);
    }
    w::VSpace(w::GapSm());
    if (!s.allowed) {
        w::Caption(("Read only: " + s.why + ".").c_str());
        w::VSpace(w::GapSm());
    }

    const char* const kActions[] = {"Apply", "Fill", "Transfer", "Move"};
    float actionW = 0.0f;
    for (const char* a : kActions) actionW = std::max(actionW, w::ButtonW(a));
    const std::string count = UnitsWord(n);
    ImGui::BeginDisabled(!s.allowed);
    w::BeginForm("##batch", actionW);

    w::FormRow("Health", "Share of each unit's maximum strength");
    w::Slider("##health", &ps.health, 1.0f, 100.0f, 0);
    if (w::FormAction() && w::PrimaryButton("Apply##health", ImVec2(w::FormActionW(), 0))) SendHealth(ps, s.ids, ps.health);

    w::FormRow("Efficiency", "Percent; 120% is the game's maximum");
    w::Slider("##eff", &ps.eff, 0.0f, 120.0f, 0);
    if (w::FormAction() && w::SecondaryButton("Apply##eff", ImVec2(w::FormActionW(), 0)))
        SendField(edits::kUnitEfficiency, ps.eff / 100.0f, s.ids, "Efficiency of " + count + " set to " + w::Number(ps.eff) + "%");

    w::FormRow("Experience", "0 to 5; veteran units have 5");
    w::Slider("##exp", &ps.exp, 0.0f, 5.0f, 2);
    if (w::FormAction() && w::SecondaryButton("Apply##exp", ImVec2(w::FormActionW(), 0)))
        SendField(edits::kUnitExperience, ps.exp, s.ids, "Experience of " + count + " set to " + w::Fixed(ps.exp, 2));

    w::FormRow("Morale");
    w::Slider("##morale", &ps.morale, 0.0f, 100.0f, 0);
    if (w::FormAction() && w::SecondaryButton("Apply##morale", ImVec2(w::FormActionW(), 0)))
        SendField(edits::kUnitMorale, ps.morale / 100.0f, s.ids, "Morale of " + count + " set to " + w::Number(ps.morale) + "%");

    w::FormRow("Fuel and supply", "Fills to each unit's base capacity (strength times the design's capacity)");
    const char* const kFillOpts[] = {"Both", "Fuel", "Supply"};
    w::Segmented("##fill", &ps.fill, kFillOpts, 3);
    if (w::FormAction() && w::SecondaryButton("Fill##fill", ImVec2(w::FormActionW(), 0))) {
        std::string why;
        bool ok = true;
        if (ps.fill != 2) ok = edits::UnitsSetField(edits::kUnitFuel, kFill, s.ids, &why);
        if (ok && ps.fill != 1) ok = edits::UnitsSetField(edits::kUnitSupply, kFill, s.ids, &why);
        ReportEdit(ok, why, std::string(ps.fill == 0 ? "Fuel and supply" : ps.fill == 1 ? "Fuel" : "Supply") + " of " + count + " filled");
    }

    w::FormRow("Panic");
    const char* const kPanicOpts[] = {"Calm", "Panicked"};
    w::Segmented("##panic", &ps.panic, kPanicOpts, 2);
    if (w::FormAction() && w::SecondaryButton("Apply##panic", ImVec2(w::FormActionW(), 0)))
        SendField(edits::kUnitPanic, ps.panic ? 1.0f : 0.0f, s.ids, count + (ps.panic ? " set to panicked" : " calmed"));

    w::FormRow("Armour upgrade", "Upgrade level 0 to 3");
    w::SliderInt("##armour", &ps.armour, 0, 3);
    if (w::FormAction() && w::SecondaryButton("Apply##armour", ImVec2(w::FormActionW(), 0)))
        SendField(edits::kUnitArmour, static_cast<float>(ps.armour), s.ids, "Armour upgrade of " + count + " set to " + std::to_string(ps.armour));

    // Owner: host only.
    std::string ownerWhy;
    const bool ownerOk = edits::Allowed(edits::kCatMilitary, edits::Rule::Host, ps.newOwner, &ownerWhy);
    w::FormRow("Owner", "Gives the units to another country. Facilities and embarked units are skipped.");
    CountryCombo("##newowner", &ps.newOwner, nullptr);
    if (w::FormAction()) {
        ImGui::BeginDisabled(!ownerOk || ps.newOwner <= 0);
        if (w::SecondaryButton("Transfer", ImVec2(w::FormActionW(), 0))) {
            std::string why;
            const bool ok = edits::UnitsChangeOwner(ps.newOwner, s.ids, &why);
            ReportEdit(ok, why, count + " given to " + CountryName(ps.newOwner));
        }
        ImGui::EndDisabled();
        if (!ownerOk) Tip(ownerWhy.c_str());
    }

    // Move to hex [experimental].
    w::FormRow("Move to hex", "Experimental. Lifts the units and places them on the hex, like the game's beammeup cheat. "
                              "Naval units need a water hex, land units a land hex.");
    {
        const float total = ImGui::CalcItemWidth();
        const float btnW = w::ButtonW("Hovered");
        const float fieldW = std::floor((total - btnW - w::GapSm() * 2.0f) * 0.5f);
        ImGui::SetNextItemWidth(fieldW);
        w::InputInt("##mx", &ps.moveX, 0, 65535);
        Tip("Hex x (column)");
        w::SameRow();
        ImGui::SetNextItemWidth(fieldW);
        w::InputInt("##my", &ps.moveY, 0, 65535);
        Tip("Hex y (row)");
        w::SameRow();
        ImGui::BeginDisabled(!hover);
        if (w::SecondaryButton("Hovered", ImVec2(btnW, 0))) {
            ps.moveX = hx;
            ps.moveY = hy;
        }
        ImGui::EndDisabled();
        Tip(hover ? "Use the hex under the game's mouse cursor" : "Move the mouse over the game map first");
    }
    if (w::FormAction() && w::SecondaryButton("Move", ImVec2(w::FormActionW(), 0))) {
        std::string why;
        const bool ok = edits::UnitsTeleport(ps.moveX, ps.moveY, s.ids, &why);
        ReportEdit(ok, why, Fmt("%s moved to %d, %d", count.c_str(), ps.moveX, ps.moveY));
    }
    w::EndForm();

    w::VSpace(w::Gap());
    const std::string destroy = "Destroy " + count;
    const std::string body = "The selected " + count + " will be removed from the game, including any units they carry. This cannot be undone.";
    w::BeginRightGroup("##destroy");
    if (w::DangerButton(destroy.c_str(), body.c_str())) {
        std::string why;
        const bool ok = edits::UnitsDestroy(s.ids, &why);
        ReportEdit(ok, why, "Destroyed " + count);
        if (ok) ps.sel.clear();
    }
    w::EndRightGroup();
    ImGui::EndDisabled();
    if (game::IsMultiplayer()) {
        w::VSpace(w::GapSm());
        w::Caption("Multiplayer: edits apply on every player's game at the next lockstep tick, so the table updates a moment later.");
    }
    w::EndCard();
}

// ------------------------------------------------------------------ unit modifiers card
struct ModDef {
    uint32_t    bit;
    const char* label;
    const char* help;
    const char* sig;          // signature the mechanism needs
    bool        host;         // host only in multiplayer
    bool        experimental;
};
const ModDef kMods[] = {
    {mods::kModInvincible, "Invincible",
     "Units take no combat damage. Losses from running out of fuel, scuttling or a sunk transport still happen, so pair it with "
     "No resupply needed.", "unit_apply_losses", false, false},
    {mods::kModNoResupply, "No Resupply Needed",
     "Fuel and supply never run out: they never drop, and every unit is refilled to its base capacity about every 15 game minutes.", "unit_ai_land",
     false, false},
    {mods::kModFastMove, "Fast Movement", "Units move about three times faster (the game's warp cheat, only for this country).",
     "unit_compute_movement", false, false},
    {mods::kModOneDayBuild, "One-Day Construction", "New units under construction are finished within about a day and a half.",
     "create_unit", false, false},
    {mods::kModBuildAnyDesign, "Build Any Design", "Every design can be built, also without the technology for it.",
     "can_build_design", false, false},
    {mods::kModMaxStats, "Max morale, efficiency, experience", "Once a day every unit gets full morale, 120% efficiency and experience 5.",
     "unit_set_strength", false, false},
    {mods::kModAutoReinforce, "Instant Reinforcement",
     "Once a day every damaged unit on the map that is not carried by a transport returns to full strength.", "unit_set_strength", false, false},
    {mods::kModInstantConstruction, "Instant Construction",
     "Experimental, host only. Once a day units in reserve or under construction go to full strength, so the game completes them "
     "the next day.", "unit_set_strength", true, true},
};
constexpr uint32_t kUnitModMask = mods::kModInvincible | mods::kModNoResupply | mods::kModFastMove | mods::kModOneDayBuild |
                                  mods::kModBuildAnyDesign | mods::kModMaxStats | mods::kModAutoReinforce | mods::kModInstantConstruction;

const mods::ModState& ModSnapshot() {
    static mods::ModState snap;
    static uint32_t rev = ~0u;
    static double at = -1.0;
    const uint32_t r = mods::Revision();
    if (r != rev || NowSeconds() - at > 1.0) {
        snap = mods::Snapshot();
        rev = r;
        at = NowSeconds();
    }
    return snap;
}

uint32_t ModFlags(int region) {
    const mods::RegionMods* m = mods::FindRegion(ModSnapshot(), game::RegionCvpId(region));
    return m ? m->flags : 0u;
}

std::string ModNames(uint32_t flags) {
    std::string s;
    for (const ModDef& d : kMods) {
        if (!(flags & d.bit)) continue;
        if (!s.empty()) s += ", ";
        s += d.label;
    }
    return s;
}

void SetMod(PageState& ps, int region, uint32_t bit, bool on) {
    std::string why;
    const bool ok = edits::SetRegionMods(region, on ? bit : 0u, on ? 0u : bit, &why);
    std::string name;
    for (const ModDef& d : kMods)
        if (d.bit == bit) name = d.label;
    ReportEdit(ok, why, name + (on ? " turned on for " : " turned off for ") + CountryName(region));
    if (ok) {
        if (ps.pendingRegion != region) ps.pendingMask = 0;
        ps.pendingRegion = region;
        ps.pendingMask |= bit;
        ps.pendingValue = on ? (ps.pendingValue | bit) : (ps.pendingValue & ~bit);
        ps.pendingRev = mods::Revision();
        ps.pendingAt = NowSeconds();
    }
}

void DrawModifiersCard(PageState& ps) {
    w::BeginCard("##mods_card");
    if (!game::RegionActive(ps.modRegion)) ps.modRegion = game::PlayerRegion();
    const std::string headHint = "for " + CountryName(ps.modRegion) + ", kept until turned off";
    w::BeginCardHeader("Unit modifiers", headHint.c_str());
    w::Badge(game::IsMultiplayer() ? "Synced to every player" : "Synced in multiplayer", theme::Info());
    w::EndCardHeader();

    w::BeginForm("##modform");
    w::FormRow("Country", "The modifiers below apply to every unit this country owns");
    CountryCombo("##modregion", &ps.modRegion, nullptr);
    w::EndForm();
    w::VSpace(w::GapSm());
    const std::string who = CountryName(ps.modRegion);
    w::Caption(("Every switch applies to all units owned by " + who +
                ". In multiplayer the state is synced to every player and re-sent after a save is loaded.").c_str());
    w::VSpace(w::Gap());

    // Pending switches show their new state until the replicated state catches up (lockstep delay).
    if (ps.pendingMask && (mods::Revision() != ps.pendingRev || NowSeconds() - ps.pendingAt > 5.0)) ps.pendingMask = 0;
    const uint32_t actual = ModFlags(ps.modRegion);
    const uint32_t shown = ps.pendingRegion == ps.modRegion ? ((actual & ~ps.pendingMask) | (ps.pendingValue & ps.pendingMask)) : actual;

    const int cols = ImGui::GetContentRegionAvail().x >= w::Px(560) ? 2 : 1;
    if (w::BeginColumns("##modgrid", cols, w::GapSm())) {
        for (const ModDef& d : kMods) {
            w::NextColumn();
            ImGui::PushID(static_cast<int>(d.bit));
            std::string why;
            const bool sigOk = sigs::Ok(d.sig);
            const bool allowed = sigOk && edits::Allowed(edits::kCatModifiers, d.host ? edits::Rule::Host : edits::Rule::Own, ps.modRegion, &why);
            if (!sigOk) why = "Unavailable: the game function for this modifier was not found in this game build";
            bool on = (shown & d.bit) != 0;
            ImGui::BeginDisabled(!allowed);
            if (w::Toggle(d.label, &on)) SetMod(ps, ps.modRegion, d.bit, on);
            ImGui::EndDisabled();
            if (!allowed) Tip(why.c_str());
            if (d.experimental) {
                w::SameRow();
                w::Badge("Experimental", theme::Warn());
            }
            w::SameRow();
            w::Help(d.help);
            ImGui::PopID();
        }
        w::EndColumns();
    }

    // Every country with unit modifiers.
    w::VSpace(w::Gap());
    std::vector<std::pair<int, uint32_t>> active;
    for (const auto& [cvp, m] : ModSnapshot().regions) {
        if (!(m.flags & kUnitModMask)) continue;
        const int idx = game::RegionIndexFromCvp(cvp);
        if (idx > 0) active.emplace_back(idx, m.flags & kUnitModMask);
    }
    std::sort(active.begin(), active.end(), [](const auto& a, const auto& b) { return _stricmp(CountryName(a.first).c_str(), CountryName(b.first).c_str()) < 0; });
    if (active.empty()) {
        w::Caption("No country has unit modifiers.");
    } else if (w::BeginTable("##active", 3)) {
        w::TableColumn("Country", -1.0f);
        w::TableColumn("Active unit modifiers", -2.4f);
        w::TableColumn("##clear", w::ButtonW("Clear"));
        w::TableHeaders();
        for (const auto& [idx, flags] : active) {
            ImGui::PushID(idx);
            w::TableRow();
            ImGui::TableNextColumn();
            w::CellText(CountryName(idx).c_str(), idx == game::PlayerRegion() ? theme::Accent() : theme::Text());
            ImGui::TableNextColumn();
            w::CellText(ModNames(flags).c_str());
            ImGui::TableNextColumn();
            std::string why;
            const bool ok = edits::Allowed(edits::kCatModifiers, (flags & mods::kRegionModHostOnly) ? edits::Rule::Host : edits::Rule::Own, idx, &why);
            ImGui::BeginDisabled(!ok);
            if (w::SecondaryButton("Clear", ImVec2(-FLT_MIN, 0))) {
                std::string err;
                const bool done = edits::SetRegionMods(idx, 0u, flags, &err);
                ReportEdit(done, err, "Unit modifiers cleared for " + CountryName(idx));
            }
            ImGui::EndDisabled();
            if (!ok) Tip(why.c_str());
            ImGui::PopID();
        }
        w::EndTable();
    }
    w::EndCard();
}

// ------------------------------------------------------------------ spawn card
void DrawSpawnCard(PageState& ps) {
    w::BeginCard("##spawn_card");
    w::CardHeader("Spawn units", "created by the game's own spawn routine");
    if (!game::Caps().units || !sigs::Ok("spawn_units")) {
        w::Caption("Spawning is unavailable: the game's spawn function was not found in this game build.");
        w::EndCard();
        return;
    }
    if (!game::RegionActive(ps.spawnRegion)) ps.spawnRegion = game::PlayerRegion();
    const DesignEntry* d = ps.spawnDesign > 0 ? FindSpawnable(ps.spawnDesign) : nullptr;
    const bool missile = d && d->info.category == UnitCategory::Missile;
    const bool onHex = ps.placement == 0;
    const game::MapInfo mi = game::Map();
    const bool haveMap = mi.width > 0 && mi.height > 0;
    const bool inBounds = !onHex || !haveMap || (ps.spawnX >= 0 && ps.spawnX < mi.width && ps.spawnY >= 0 && ps.spawnY < mi.height);
    int hx = 0, hy = 0;
    const bool hover = game::HoverHex(hx, hy);

    w::BeginForm("##spawnform");
    w::FormRow("Design", "Facilities are placed from Map, Place facility. Designs the game marks as not buildable are not listed.");
    DesignCombo("##design", &ps.spawnDesign);

    w::FormRow("Owner");
    CountryCombo("##spawnowner", &ps.spawnRegion, nullptr);

    w::FormRow("Count", missile ? "Missile designs add one stockpile unit per spawn" : "1 to 200 units");
    w::SliderInt("##count", &ps.spawnCount, 1, 200);

    w::FormRow("Placement", "Default hex lets the game pick the country's spawn hex");
    const char* const kPlace[] = {"On a hex", "Default hex"};
    w::Segmented("##place", &ps.placement, kPlace, 2);

    w::FormRow("Hex");
    {
        ImGui::BeginDisabled(!onHex);
        const float total = ImGui::CalcItemWidth();
        const float btnW = w::ButtonW("Hovered");
        const float fieldW = std::floor((total - btnW - w::GapSm() * 2.0f) * 0.5f);
        ImGui::SetNextItemWidth(fieldW);
        w::InputInt("##sx", &ps.spawnX, 0, 65535);
        Tip("Hex x (column)");
        w::SameRow();
        ImGui::SetNextItemWidth(fieldW);
        w::InputInt("##sy", &ps.spawnY, 0, 65535);
        Tip("Hex y (row)");
        w::SameRow();
        ImGui::BeginDisabled(!hover);
        if (w::SecondaryButton("Hovered", ImVec2(btnW, 0))) {
            ps.spawnX = hx;
            ps.spawnY = hy;
        }
        ImGui::EndDisabled();
        Tip(hover ? "Use the hex under the game's mouse cursor" : "Move the mouse over the game map first");
        ImGui::EndDisabled();
    }
    if (onHex && haveMap) {
        const std::string where = inBounds ? "Hex owner: " + CountryName(game::HexOwner(ps.spawnX, ps.spawnY))
                                           : Fmt("Outside the %d x %d map", mi.width, mi.height);
        w::FormText("", where.c_str(), inBounds ? theme::TextMuted() : theme::Bad());
    }

    w::FormRow("Options");
    {
        // One row when the three switches fit, otherwise one switch per row.
        const float total = ImGui::CalcItemWidth();
        const bool oneRow = w::ToggleW("Reserve") + w::ToggleW("Veteran") + w::ToggleW("Full supply") + w::Gap() * 2.0f <= total;
        ImGui::BeginDisabled(!onHex);
        w::Toggle("Reserve", &ps.reserve);
        ImGui::EndDisabled();
        Tip("Start the units in reserve (not deployed)");
        if (oneRow) ImGui::SameLine(0.0f, w::Gap());
        else w::FormRow("");
        w::Toggle("Veteran", &ps.veteran);
        Tip("The game's veteran spawn: 120% efficiency, experience 5, full morale");
        if (oneRow) ImGui::SameLine(0.0f, w::Gap());
        else w::FormRow("");
        w::Toggle("Full supply", &ps.fullSupply);
        Tip("Start with full fuel and supply");
    }

    w::FormRow("Experience", "Overrides the experience the game gives new units (0 to 5)");
    {
        const float total = ImGui::CalcItemWidth();
        w::Toggle("##setexp", &ps.setExp);
        w::SameRow();
        ImGui::SetNextItemWidth(total - w::ToggleW("") - w::GapSm());
        ImGui::BeginDisabled(!ps.setExp);
        w::Slider("##spawnexp", &ps.spawnExp, 0.0f, 5.0f, 2);
        ImGui::EndDisabled();
    }

    w::FormRow("Strength", "Share of the design's maximum strength");
    w::Slider("##spawnstr", &ps.spawnStr, 10.0f, 100.0f, 0);
    w::EndForm();

    w::VSpace(w::Gap());
    std::string why;
    const bool allowed = edits::Allowed(edits::kCatMilitary, edits::Rule::Own, ps.spawnRegion, &why);
    const bool ready = d && ps.spawnRegion > 0 && inBounds && allowed;
    const std::string label = missile ? std::string("Spawn stockpile") : "Spawn " + UnitsWord(static_cast<size_t>(ps.spawnCount));
    const char* state = !d ? "Choose a design" : ps.spawnRegion <= 0 ? "Choose an owner" : !inBounds ? "Pick a hex on the map" : !allowed ? why.c_str() : "";
    if (*state) {
        ImGui::AlignTextToFramePadding();
        MutedFit(state, ImGui::GetContentRegionAvail().x - w::ButtonW(label.c_str()) - w::Gap());
        ImGui::SameLine();
    }
    w::BeginButtonRow(1, false, true);
    ImGui::BeginDisabled(!ready);
    if (w::RowButton(label.c_str(), w::ButtonKind::Primary)) {
        uint8_t flags = 0;
        if (!onHex) flags |= edits::kSpawnDefaultHex;
        if (onHex && ps.reserve) flags |= edits::kSpawnReserve;
        if (ps.veteran) flags |= edits::kSpawnVeteran;
        if (ps.fullSupply) flags |= edits::kSpawnFullSupply;
        std::string err;
        const bool ok = edits::SpawnUnitsEx(ps.spawnRegion, ps.spawnDesign, ps.spawnCount, ps.spawnX, ps.spawnY, flags,
                                            ps.setExp ? ps.spawnExp : -1.0f, ps.spawnStr / 100.0f, &err);
        const std::string where = onHex ? Fmt("at %d, %d", ps.spawnX, ps.spawnY) : std::string("at the default hex");
        ReportEdit(ok, err, Fmt("Spawned %d x %s for %s %s", ps.spawnCount, d->name.c_str(), CountryName(ps.spawnRegion).c_str(), where.c_str()));
        ps.at = -1.0;
    }
    ImGui::EndDisabled();
    w::EndButtonRow();
    w::EndCard();
}

// ------------------------------------------------------------------ reinforcements card
void DrawForcesCard(PageState& ps) {
    w::BeginCard("##forces_card");
    w::CardHeader("Reinforcements and losses", "for one country at a time");
    if (!game::RegionActive(ps.forceRegion)) ps.forceRegion = game::PlayerRegion();
    const std::string name = CountryName(ps.forceRegion);
    std::string ownWhy, hostWhy;
    const bool ownOk = edits::Allowed(edits::kCatMilitary, edits::Rule::Own, ps.forceRegion, &ownWhy);
    const bool hostOk = edits::Allowed(edits::kCatMilitary, edits::Rule::Host, ps.forceRegion, &hostWhy);

    const char* const kActions[] = {"Refill", "Spawn", "Destroy"};
    float actionW = 0.0f;
    for (const char* a : kActions) actionW = std::max(actionW, w::ButtonW(a));
    w::BeginForm("##forcesform", actionW);
    w::FormRow("Country");
    CountryCombo("##forceregion", &ps.forceRegion, nullptr);

    w::FormRow("Refill Every Unit", "Strength, fuel, supply, morale and efficiency of every unit to maximum");
    ImGui::AlignTextToFramePadding();
    MutedFit("Every unit of " + name, ImGui::CalcItemWidth());
    if (w::FormAction()) {
        ImGui::BeginDisabled(!ownOk || !game::Caps().actions);
        if (w::SecondaryButton("Refill", ImVec2(w::FormActionW(), 0))) {
            std::string why;
            const bool ok = edits::RefillUnits(ps.forceRegion, &why);
            ReportEdit(ok, why, "All units of " + name + " refilled");
            ps.at = -1.0;
        }
        ImGui::EndDisabled();
        if (!ownOk) Tip(ownWhy.c_str());
    }

    w::FormRow("Best Units Per Class", "Spawns the strongest buildable design of every unit class at the country's spawn hex, as veterans with full supply");
    w::SliderInt("##perclass", &ps.perClass, 1, 20);
    if (w::FormAction()) {
        ImGui::BeginDisabled(!ownOk || !sigs::Ok("darran_stat_table") || !sigs::Ok("region_capital_hex"));
        if (w::SecondaryButton("Spawn##best", ImVec2(w::FormActionW(), 0))) {
            std::string why;
            const bool ok = edits::SpawnBestUnits(ps.forceRegion, ps.perClass, &why);
            ReportEdit(ok, why, Fmt("Best-in-class reinforcements for %s (%d per class)", name.c_str(), ps.perClass));
            ps.at = -1.0;
        }
        ImGui::EndDisabled();
        if (!ownOk) Tip(ownWhy.c_str());
    }

    w::FormRow("Decimate", "Host only. Destroys a random share of the units. Facilities are never hit.");
    const char* const kModes[] = {"Its enemies", "Its own units"};
    w::Segmented("##decmode", &ps.decMode, kModes, 2);
    w::FormRow("Share destroyed");
    w::SliderInt("##decpct", &ps.decPct, 1, 100, "%");
    if (w::FormAction()) {
        ImGui::BeginDisabled(!hostOk || !sigs::Ok("destroy_unit"));
        const std::string body = ps.decMode == 0
                                     ? Fmt("About %d%% of the units of every country at war with %s are destroyed. This cannot be undone.", ps.decPct, name.c_str())
                                     : Fmt("About %d%% of the units of %s are destroyed. This cannot be undone.", ps.decPct, name.c_str());
        if (w::DangerButton("Destroy##decimate", body.c_str())) {
            std::string why;
            const bool ok = edits::Decimate(ps.forceRegion, ps.decMode, ps.decPct, &why);
            ReportEdit(ok, why, ps.decMode == 0 ? "Decimated the enemies of " + name : "Decimated the units of " + name);
            ps.at = -1.0;
        }
        ImGui::EndDisabled();
        if (!hostOk) Tip(hostWhy.c_str());
    }
    w::EndForm();
    w::EndCard();
}

// ------------------------------------------------------------------ page
void DrawMilitary() {
    PageState& ps = St();
    if (!ps.init) {
        ps.init = true;
        const int p = game::PlayerRegion();
        const int me = game::RegionActive(p) ? p : 0;
        ps.owner = 0;
        ps.modRegion = ps.spawnRegion = ps.forceRegion = ps.newOwner = me;
        int hx = 0, hy = 0;
        if (game::HoverHex(hx, hy)) {
            ps.spawnX = hx;
            ps.spawnY = hy;
        }
    }
    Refresh(ps, false);
    DrawUnitsCard(ps);
    w::CardGap();
    DrawSelectionCard(ps);
    w::CardGap();
    DrawModifiersCard(ps);
    w::CardGap();
    DrawSpawnCard(ps);
    w::CardGap();
    DrawForcesCard(ps);
}

bool MilitaryAvailable() { return game::InGame() && game::Caps().units; }

} // namespace

void RegisterMilitaryPage() {
    RegisterPage(Page{"military", "Military", "Forces", "Units, modifiers and spawning", &DrawMilitary, &MilitaryAvailable});
}

} // namespace sc::ui
