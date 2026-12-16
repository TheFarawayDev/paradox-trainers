// Forces > Technology (FEATURES_SPEC 2.7, WP6). For one chosen country:
//   * an overview (technologies known, unit designs available, research blocks),
//   * a searchable, sortable table of technologies or unit designs with status and research-block
//     columns, multi-select (click, Ctrl+click, Shift+click) and bulk actions,
//   * a detail card for the focused row (grant / revoke with the revoke cascade preview, unlock / lock a
//     design, block / unblock research),
//   * bulk changes: grant every technology up to a level, copy known technology from another country.
// Static scenario data (names, levels, design types) is cached for 30 s; the country's known bits are
// re-read at most once per second; research blocks come from the replicated ModState (cached by revision).
// Every change goes through edits.h (sync commands); this file never writes game memory.
#include "ui/ui.h"
#include "core/core.h"
#include "game/edits.h"
#include "game/game.h"
#include "game/mods.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace sc::ui {
void RegisterTechPage();

namespace {

constexpr int kViewTech = 0, kViewDesign = 1;
constexpr int kFilterAll = 0, kFilterKnown = 1, kFilterUnknown = 2, kFilterBlocked = 3;
constexpr int kVisibleRows = 10;      // table body rows before it scrolls
constexpr int kMaxBulk = 200;         // commands per bulk click
constexpr int kMaxPreviewNames = 8;   // names listed in the cascade tooltip

// ------------------------------------------------------------------ small helpers
float DenseRowH() { return w::Px(w::tok::kSpace6 + w::tok::kSpace1); }   // kit dense table row (28)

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

std::string Plural(int n, const char* one, const char* many) { return w::Number(n) + " " + (n == 1 ? one : many); }

void DisabledTip(bool disabled, const std::string& why) {
    if (disabled && !why.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", why.c_str());
}

// Kit row button that can be disabled with a reason (tooltip).
bool RowAction(const char* label, w::ButtonKind kind, bool enabled, const std::string& why) {
    ImGui::BeginDisabled(!enabled);
    const bool r = w::RowButton(label, kind);
    ImGui::EndDisabled();
    DisabledTip(!enabled, why);
    return r && enabled;
}

void Report(bool ok, const std::string& why, const std::string& what) {
    if (ok) {
        if (game::IsMultiplayer()) Toast(ToastKind::Success, "%s (queued for the next lockstep tick)", what.c_str());
        else Toast(ToastKind::Success, "%s", what.c_str());
    } else {
        Toast(ToastKind::Error, "%s: %s", what.c_str(), why.empty() ? "the edit could not be queued" : why.c_str());
    }
}

// Bulk result: one toast for the whole batch.
void ReportBulk(int ok, int failed, const std::string& firstWhy, const std::string& what) {
    if (ok == 0) {
        Toast(ToastKind::Error, "%s: %s", what.c_str(), firstWhy.empty() ? "nothing was queued" : firstWhy.c_str());
        return;
    }
    std::string msg = what + ": " + w::Number(ok) + " queued";
    if (failed > 0) msg += ", " + w::Number(failed) + " skipped";
    Toast(failed > 0 ? ToastKind::Warning : ToastKind::Success, "%s", msg.c_str());
}

// ------------------------------------------------------------------ countries
struct CountryRow {
    int         index = 0;
    std::string name;
};
struct CountryCache {
    double                  at = -1.0;
    std::vector<CountryRow> rows;   // sorted by name
};
CountryCache& Countries() {
    static CountryCache c;
    const double now = NowSeconds();
    if (c.at >= 0.0 && now - c.at < 1.0) return c;
    c.at = now;
    c.rows.clear();
    const int maxIdx = std::clamp(game::RegionMaxIndex(), 0, 0x3FF);
    for (int i = 1; i <= maxIdx; ++i) {
        if (!game::RegionActive(i)) continue;
        CountryRow r;
        r.index = i;
        r.name = game::RegionName(i);
        if (r.name.empty()) r.name = "Country " + std::to_string(i);
        c.rows.push_back(std::move(r));
    }
    std::sort(c.rows.begin(), c.rows.end(), [](const CountryRow& a, const CountryRow& b) {
        const int cmp = _stricmp(a.name.c_str(), b.name.c_str());
        return cmp != 0 ? cmp < 0 : a.index < b.index;
    });
    return c;
}

std::string CountryName(int index) {
    for (const CountryRow& r : Countries().rows)
        if (r.index == index) return r.name;
    return index > 0 ? "Country " + std::to_string(index) : std::string("None");
}

// Searchable country picker (kit combo). Width = SetNextItemWidth / form value column.
bool CountryPicker(const char* id, int* region, int exclude = 0, const char* noneLabel = "Choose a country") {
    const int player = game::PlayerRegion();
    std::string preview = *region > 0 ? CountryName(*region) : std::string(noneLabel);
    if (*region > 0 && *region == player) preview += " (you)";
    bool changed = false;
    static char filter[64] = {};
    if (w::BeginCombo(id, preview.c_str(), ImGuiComboFlags_HeightLargest)) {
        if (ImGui::IsWindowAppearing()) {
            filter[0] = '\0';
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(-FLT_MIN);
        w::SearchBox("##find", filter, sizeof(filter), "Search countries");
        const std::vector<CountryRow>& rows = Countries().rows;
        const float listH = DenseRowH() * static_cast<float>(std::clamp(static_cast<int>(rows.size()), 1, kVisibleRows));
        if (ImGui::BeginChild("##countries", ImVec2(0.0f, listH))) {
            int shown = 0;
            for (const CountryRow& r : rows) {
                if (r.index == exclude || !ContainsNoCase(r.name, filter)) continue;
                ++shown;
                ImGui::PushID(r.index);
                const std::string label = r.index == player ? r.name + " (you)" : r.name;
                if (w::ComboItem(label.c_str(), *region == r.index)) {
                    if (*region != r.index) changed = true;
                    *region = r.index;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::PopID();
            }
            if (shown == 0) w::Muted("No country matches the search.");
        }
        ImGui::EndChild();
        w::EndCombo();
    }
    return changed;
}

// ------------------------------------------------------------------ page state
struct TechRow {
    int         id = 0;
    std::string name;
    int         level = -1;
};
struct DesignRow {
    int         id = 0;
    std::string name;
    const char* type = "Other";
};

struct PageState {
    bool init = false;
    int  region = 0;
    int  view = kViewTech;
    int  filter[2] = {kFilterAll, kFilterAll};
    char search[2][96] = {};
    bool closeNode = true;

    // static data
    double                 dataAt = -1.0;
    int                    dataTechCount = -1;
    std::vector<TechRow>   techs;          // real technologies only
    std::vector<int>       techPos;        // tech id -> index in techs (-1)
    int                    maxLevel = 0;
    std::vector<DesignRow> designs;        // valid designs only
    std::vector<int>       designPos;      // design id -> index in designs (-1)

    // per-country state
    int                  knownFor = -1;
    double               knownAt = -1.0;
    std::vector<uint8_t> techKnown;        // by row
    std::vector<uint8_t> designKnown;      // by row
    int                  techKnownCount = 0, designKnownCount = 0;
    uint32_t             modsRev = 0xFFFFFFFFu;
    int                  modsFor = -1;
    std::vector<uint8_t> techBlocked, designBlocked;   // by row
    int                  blockedCount = 0;

    // table views (row indices), selection and focus (by row index)
    std::vector<int>     viewRows[2];
    bool                 viewDirty[2] = {true, true};
    bool                 narrow[2] = {false, false};
    std::vector<uint8_t> selected[2];
    int                  anchor[2] = {-1, -1};
    int                  focus[2] = {-1, -1};

    // revoke cascade preview for the focused technology
    int              cascadeFor = -1;
    std::vector<int> cascadeTechs, cascadeDesigns;

    // bulk changes
    int  grantLevel = 0;            // 0 = every level
    int  copyFrom = 0;
    bool copyTechs = true, copyDesigns = true, copyFlags = false;
};

PageState& St() {
    static PageState s;
    return s;
}

const char* DesignTypeName(game::UnitCategory c) {
    switch (c) {
    case game::UnitCategory::Land: return "Land";
    case game::UnitCategory::Air: return "Air";
    case game::UnitCategory::Naval: return "Naval";
    case game::UnitCategory::Missile: return "Missile";
    case game::UnitCategory::Facility: return "Facility";
    default: return "Other";
    }
}

void RefreshStatic(PageState& ps) {
    const double now = NowSeconds();
    const int count = std::clamp(game::TechCount(), 0, 0x10000);
    if (count == ps.dataTechCount && now - ps.dataAt < 30.0) return;
    ps.dataAt = now;
    ps.dataTechCount = count;

    // Technologies: the table is sparse. Slots without a real name (the "Tech <id>" fallback) or without a
    // level are unused; they are hidden whenever at least one real name was found.
    ps.techs.clear();
    ps.techPos.assign(static_cast<size_t>(count), -1);
    ps.maxLevel = 0;
    std::vector<TechRow> all;
    int real = 0;
    for (int id = 1; id < count; ++id) {
        TechRow r;
        r.id = id;
        r.name = game::TechName(id);
        r.level = edits::TechLevel(id);
        const bool fallback = r.name.empty() || r.name == "Tech " + std::to_string(id);
        real += fallback ? 0 : 1;
        if (fallback) r.name.clear();
        all.push_back(std::move(r));
    }
    for (TechRow& r : all) {
        if (real > 0 && r.name.empty()) continue;
        if (r.name.empty()) r.name = "Tech " + std::to_string(r.id);
        ps.techPos[static_cast<size_t>(r.id)] = static_cast<int>(ps.techs.size());
        ps.maxLevel = std::max(ps.maxLevel, r.level);
        ps.techs.push_back(std::move(r));
    }

    ps.designs.clear();
    const int maxId = std::clamp(game::DesignMaxId(), 0, 0xFFFF);
    ps.designPos.assign(static_cast<size_t>(maxId) + 1, -1);
    game::DesignInfo di;
    for (int id = 1; id <= maxId; ++id) {
        if (!game::ReadDesign(id, di)) continue;
        DesignRow r;
        r.id = id;
        r.name = di.name.empty() ? "Design " + std::to_string(id) : di.name;
        r.type = DesignTypeName(di.category);
        ps.designPos[static_cast<size_t>(id)] = static_cast<int>(ps.designs.size());
        ps.designs.push_back(std::move(r));
    }

    for (int v = 0; v < 2; ++v) {
        const size_t n = v == kViewTech ? ps.techs.size() : ps.designs.size();
        ps.selected[v].assign(n, 0);
        if (ps.focus[v] >= static_cast<int>(n)) ps.focus[v] = -1;
        ps.anchor[v] = -1;
        ps.viewDirty[v] = true;
    }
    ps.grantLevel = std::clamp(ps.grantLevel, 0, ps.maxLevel);
    ps.cascadeFor = -1;
    ps.knownAt = -1.0;
    ps.modsRev = 0xFFFFFFFFu;
}

void RefreshCountry(PageState& ps, bool force) {
    const double now = NowSeconds();
    if (force || ps.knownFor != ps.region || now - ps.knownAt > 1.0) {
        ps.knownFor = ps.region;
        ps.knownAt = now;
        ps.techKnown.assign(ps.techs.size(), 0);
        ps.designKnown.assign(ps.designs.size(), 0);
        ps.techKnownCount = ps.designKnownCount = 0;
        if (ps.region > 0) {
            for (size_t i = 0; i < ps.techs.size(); ++i) {
                const bool k = game::TechKnown(ps.region, ps.techs[i].id);
                ps.techKnown[i] = k ? 1 : 0;
                ps.techKnownCount += k ? 1 : 0;
            }
            for (size_t i = 0; i < ps.designs.size(); ++i) {
                const bool k = edits::DesignKnown(ps.region, ps.designs[i].id);
                ps.designKnown[i] = k ? 1 : 0;
                ps.designKnownCount += k ? 1 : 0;
            }
        }
        for (int v = 0; v < 2; ++v)
            if (ps.filter[v] == kFilterKnown || ps.filter[v] == kFilterUnknown) ps.viewDirty[v] = true;
    }
    const uint32_t rev = mods::Revision();
    if (force || rev != ps.modsRev || ps.modsFor != ps.region || ps.techBlocked.size() != ps.techs.size() ||
        ps.designBlocked.size() != ps.designs.size()) {
        ps.modsRev = rev;
        ps.modsFor = ps.region;
        ps.techBlocked.assign(ps.techs.size(), 0);
        ps.designBlocked.assign(ps.designs.size(), 0);
        ps.blockedCount = 0;
        const uint16_t cvp = ps.region > 0 ? game::RegionCvpId(ps.region) : 0;
        if (cvp) {
            const mods::ModState s = mods::Snapshot();
            for (const mods::ResearchLock& l : s.researchLocks) {
                if (l.cvp != cvp) continue;
                if (l.kind == edits::kResearchLockTech && l.id < ps.techPos.size() && ps.techPos[l.id] >= 0) {
                    ps.techBlocked[static_cast<size_t>(ps.techPos[l.id])] = 1;
                    ++ps.blockedCount;
                } else if (l.kind == edits::kResearchLockDesign && l.id < ps.designPos.size() && ps.designPos[l.id] >= 0) {
                    ps.designBlocked[static_cast<size_t>(ps.designPos[l.id])] = 1;
                    ++ps.blockedCount;
                }
            }
        }
        for (int v = 0; v < 2; ++v)
            if (ps.filter[v] == kFilterBlocked) ps.viewDirty[v] = true;
    }
}

// Row accessors per view.
size_t RowCount(const PageState& ps, int v) { return v == kViewTech ? ps.techs.size() : ps.designs.size(); }
int RowId(const PageState& ps, int v, int row) { return v == kViewTech ? ps.techs[static_cast<size_t>(row)].id : ps.designs[static_cast<size_t>(row)].id; }
const std::string& RowName(const PageState& ps, int v, int row) {
    return v == kViewTech ? ps.techs[static_cast<size_t>(row)].name : ps.designs[static_cast<size_t>(row)].name;
}
bool RowKnown(const PageState& ps, int v, int row) {
    const std::vector<uint8_t>& k = v == kViewTech ? ps.techKnown : ps.designKnown;
    return static_cast<size_t>(row) < k.size() && k[static_cast<size_t>(row)] != 0;
}
bool RowBlocked(const PageState& ps, int v, int row) {
    const std::vector<uint8_t>& b = v == kViewTech ? ps.techBlocked : ps.designBlocked;
    return static_cast<size_t>(row) < b.size() && b[static_cast<size_t>(row)] != 0;
}

void BuildView(PageState& ps, int v, const ImGuiTableSortSpecs* specs, bool narrow) {
    std::vector<int>& out = ps.viewRows[v];
    out.clear();
    const char* needle = ps.search[v];
    const size_t n = RowCount(ps, v);
    for (size_t i = 0; i < n; ++i) {
        const int row = static_cast<int>(i);
        const bool known = RowKnown(ps, v, row);
        switch (ps.filter[v]) {
        case kFilterKnown: if (!known) continue; break;
        case kFilterUnknown: if (known) continue; break;
        case kFilterBlocked: if (!RowBlocked(ps, v, row)) continue; break;
        default: break;
        }
        if (needle[0] && !ContainsNoCase(RowName(ps, v, row), needle) && std::to_string(RowId(ps, v, row)) != needle) continue;
        out.push_back(row);
    }
    if (!specs || specs->SpecsCount == 0) return;
    const ImGuiTableColumnSortSpecs& sp = specs->Specs[0];
    const bool asc = sp.SortDirection != ImGuiSortDirection_Descending;
    std::stable_sort(out.begin(), out.end(), [&](int a, int b) {
        int c = 0;
        // Narrow tables have three columns (id, name, status): column 2 sorts by status.
        const int col = narrow && sp.ColumnIndex == 2 ? 3 : sp.ColumnIndex;
        switch (col) {
        case 0: c = RowId(ps, v, a) - RowId(ps, v, b); break;
        case 1: c = _stricmp(RowName(ps, v, a).c_str(), RowName(ps, v, b).c_str()); break;
        case 2:
            if (v == kViewTech) c = ps.techs[static_cast<size_t>(a)].level - ps.techs[static_cast<size_t>(b)].level;
            else c = std::strcmp(ps.designs[static_cast<size_t>(a)].type, ps.designs[static_cast<size_t>(b)].type);
            break;
        case 3: c = static_cast<int>(RowKnown(ps, v, a)) - static_cast<int>(RowKnown(ps, v, b)); break;
        case 4: c = static_cast<int>(RowBlocked(ps, v, a)) - static_cast<int>(RowBlocked(ps, v, b)); break;
        default: break;
        }
        if (c == 0) c = RowId(ps, v, a) - RowId(ps, v, b);
        return asc ? c < 0 : c > 0;
    });
}

// Selected rows that are visible in the current view, in view order.
std::vector<int> SelectedInView(const PageState& ps, int v) {
    std::vector<int> out;
    for (int row : ps.viewRows[v])
        if (static_cast<size_t>(row) < ps.selected[v].size() && ps.selected[v][static_cast<size_t>(row)]) out.push_back(row);
    return out;
}

void ClickRow(PageState& ps, int v, int vi) {
    const ImGuiIO& io = ImGui::GetIO();
    std::vector<uint8_t>& sel = ps.selected[v];
    const std::vector<int>& view = ps.viewRows[v];
    const int row = view[static_cast<size_t>(vi)];
    if (io.KeyShift && ps.anchor[v] >= 0) {
        const auto it = std::find(view.begin(), view.end(), ps.anchor[v]);
        const int a = it == view.end() ? vi : static_cast<int>(it - view.begin());
        if (!io.KeyCtrl) std::fill(sel.begin(), sel.end(), uint8_t{0});
        for (int i = std::min(a, vi); i <= std::max(a, vi); ++i) sel[static_cast<size_t>(view[static_cast<size_t>(i)])] = 1;
    } else if (io.KeyCtrl) {
        sel[static_cast<size_t>(row)] ^= 1;
        ps.anchor[v] = row;
    } else {
        std::fill(sel.begin(), sel.end(), uint8_t{0});
        sel[static_cast<size_t>(row)] = 1;
        ps.anchor[v] = row;
    }
    ps.focus[v] = row;
}

// Permission (same rules as the apply side).
bool AllowedFor(edits::Rule rule, int region, std::string& why) {
    why.clear();
    return edits::Allowed(edits::kCatTechnology, rule, region, &why);
}
edits::Rule OwnOrHost(int region) { return region == game::PlayerRegion() ? edits::Rule::Own : edits::Rule::Host; }

bool SigsOk(std::initializer_list<const char*> names, std::string& why) {
    for (const char* n : names) {
        if (!sigs::Ok(n)) {
            why = "Unavailable: the signature " + std::string(n) + " did not resolve for this game build";
            return false;
        }
    }
    return true;
}

// ------------------------------------------------------------------ overview card
void DrawOverview(PageState& ps) {
    w::BeginCard("##tech_overview");
    w::BeginCardHeader("Country");
    w::CardHeaderRight();
    ImGui::SetNextItemWidth(w::Px(w::tok::kSpace8 * 8));
    if (CountryPicker("##tech_country", &ps.region)) {
        RefreshCountry(ps, true);
        ps.viewDirty[0] = ps.viewDirty[1] = true;
    }
    w::EndCardHeader();

    if (w::BeginColumns("##tech_stats", 3)) {
        const int nt = static_cast<int>(ps.techs.size()), nd = static_cast<int>(ps.designs.size());
        const std::string t = w::Number(ps.techKnownCount) + " of " + w::Number(nt);
        const std::string d = w::Number(ps.designKnownCount) + " of " + w::Number(nd);
        const std::string tp = nt > 0 ? w::Percent(static_cast<double>(ps.techKnownCount) / nt) + " researched" : std::string("none loaded");
        const std::string dp = nd > 0 ? w::Percent(static_cast<double>(ps.designKnownCount) / nd) + " available" : std::string("none loaded");
        w::NextColumn();
        w::Stat("Technologies", t.c_str(), tp.c_str());
        w::NextColumn();
        w::Stat("Unit designs", d.c_str(), dp.c_str());
        w::NextColumn();
        w::Stat("Research blocks", w::Number(ps.blockedCount).c_str(), ps.blockedCount > 0 ? "enforced every day" : "none for this country",
                ps.blockedCount > 0 ? theme::Warn() : ImVec4(0, 0, 0, 0));
        w::EndColumns();
    }
    if (game::IsMultiplayer()) {
        w::VSpace(w::Gap());
        w::Caption("Multiplayer: changes are applied on every player's game at the next lockstep tick.");
    }
    w::EndCard();
}

// ------------------------------------------------------------------ table card
void DrawToolbar(PageState& ps, int v) {
    static const char* const kFilters[2][4] = {{"All", "Known", "Not known", "Blocked"}, {"All", "Available", "Not available", "Blocked"}};
    float segW = 0.0f;
    for (const char* l : kFilters[v]) segW += w::ButtonW(l);
    const float avail = ImGui::GetContentRegionAvail().x;
    const bool stack = avail - segW - w::GapSm() < w::Px(w::tok::kSpace8 * 6);   // keep the search usable
    ImGui::SetNextItemWidth(stack ? avail : avail - segW - w::GapSm());
    if (w::SearchBox("##search", ps.search[v], sizeof(ps.search[v]), v == kViewTech ? "Search technologies or type an id" : "Search designs or type an id"))
        ps.viewDirty[v] = true;
    if (stack) w::VSpace(w::GapSm());
    else w::SameRow();
    ImGui::SetNextItemWidth(stack ? avail : segW);
    if (w::Segmented("##filter", &ps.filter[v], kFilters[v], 4, stack)) ps.viewDirty[v] = true;
}

void DrawTable(PageState& ps, int v) {
    const float rowH = DenseRowH();
    // Fits the rows (last frame's count), up to kVisibleRows; then it scrolls.
    const int fit = std::clamp(static_cast<int>(ps.viewRows[v].size()), 1, kVisibleRows);
    const float height = rowH * static_cast<float>(fit + 1);
    // Narrow windows: id, name and status only (a research block shows as the status), so the name
    // column keeps a readable width.
    const bool narrow = ImGui::GetContentRegionAvail().x < w::Px(w::tok::kSpace8 * 20);
    const char* id = v == kViewTech ? (narrow ? "##techs_n" : "##techs") : (narrow ? "##designs_n" : "##designs");
    if (narrow != ps.narrow[v]) {
        ps.narrow[v] = narrow;
        ps.viewDirty[v] = true;
    }
    if (!w::BeginTable(id, narrow ? 3 : 5, ImGuiTableFlags_Sortable, height, true)) return;
    w::TableColumn("Id", w::Px(narrow ? w::tok::kSpace8 + w::tok::kSpace4 : w::tok::kSpace8 + w::tok::kSpace6), w::Align::Right);
    w::TableColumn(v == kViewTech ? "Technology" : "Design", 0.0f, w::Align::Left, ImGuiTableColumnFlags_DefaultSort);
    if (!narrow) w::TableColumn(v == kViewTech ? "Level" : "Type", w::Px(w::tok::kSpace8 * 2), v == kViewTech ? w::Align::Right : w::Align::Left);
    w::TableColumn("Status", w::Px(w::tok::kSpace8 * 3 + w::tok::kSpace4));
    if (!narrow) w::TableColumn("Research", w::Px(w::tok::kSpace8 * 3));
    w::TableHeaders();
    ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs();
    if (ps.viewDirty[v] || (specs && specs->SpecsDirty)) {
        BuildView(ps, v, specs, narrow);
        ps.viewDirty[v] = false;
        if (specs) specs->SpecsDirty = false;
    }
    const std::vector<int>& view = ps.viewRows[v];
    const float lineH = rowH - w::Px(w::tok::kSpace2);
    ImGuiListClipper clip;
    clip.Begin(static_cast<int>(view.size()), rowH);
    while (clip.Step()) {
        for (int vi = clip.DisplayStart; vi < clip.DisplayEnd; ++vi) {
            const int row = view[static_cast<size_t>(vi)];
            const bool known = RowKnown(ps, v, row);
            const bool sel = ps.selected[v][static_cast<size_t>(row)] != 0;
            ImGui::PushID(row);
            w::TableRow();
            ImGui::TableNextColumn();
            const ImVec2 cell = ImGui::GetCursorScreenPos();
            if (ImGui::Selectable("##row", sel, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap, ImVec2(0.0f, lineH)))
                ClickRow(ps, v, vi);
            ImGui::SetCursorScreenPos(cell);
            w::CellMono(std::to_string(RowId(ps, v, row)).c_str(), theme::TextMuted());
            ImGui::TableNextColumn();
            w::CellText(RowName(ps, v, row).c_str(), known ? theme::Text() : theme::TextMuted());
            const bool blocked = RowBlocked(ps, v, row);
            if (!narrow) {
                ImGui::TableNextColumn();
                if (v == kViewTech) {
                    const int lv = ps.techs[static_cast<size_t>(row)].level;
                    w::CellMono(lv >= 0 ? std::to_string(lv).c_str() : "-", theme::TextMuted());
                } else {
                    w::CellText(ps.designs[static_cast<size_t>(row)].type, theme::TextMuted());
                }
            }
            ImGui::TableNextColumn();
            if (narrow && blocked) w::Badge("Blocked", theme::Warn());
            else if (v == kViewTech) w::Badge(known ? "Known" : "Not known", known ? theme::Good() : theme::TextMuted());
            else w::Badge(known ? "Available" : "Not available", known ? theme::Good() : theme::TextMuted());
            if (!narrow) {
                ImGui::TableNextColumn();
                if (blocked) w::Badge("Blocked", theme::Warn());
                else w::CellText("-", theme::TextMuted());
            }
            ImGui::PopID();
        }
    }
    w::EndTable();
}

// Bulk actions on the selected rows (techs: grant / revoke / block / unblock; designs: unlock / lock /
// block / unblock). Each row is one sync command; at most kMaxBulk per click.
void RunBulk(PageState& ps, int v, int action, const std::vector<int>& rows) {
    int ok = 0, failed = 0;
    std::string firstWhy;
    const int region = ps.region;
    for (int row : rows) {
        if (ok + failed >= kMaxBulk) break;
        const int id = RowId(ps, v, row);
        std::string why;
        bool r = false;
        if (v == kViewTech) {
            switch (action) {
            case 0: r = edits::GrantTech(region, id, ps.closeNode, &why); break;
            case 1: r = edits::RevokeTech(region, id, &why); break;
            case 2: r = edits::SetResearchLock(region, edits::kResearchLockTech, id, true, &why); break;
            default: r = edits::SetResearchLock(region, edits::kResearchLockTech, id, false, &why); break;
            }
        } else {
            switch (action) {
            case 0: r = edits::UnlockDesign(region, id, &why); break;
            case 1: r = edits::LockDesign(region, id, &why); break;
            case 2: r = edits::SetResearchLock(region, edits::kResearchLockDesign, id, true, &why); break;
            default: r = edits::SetResearchLock(region, edits::kResearchLockDesign, id, false, &why); break;
            }
        }
        if (r) ++ok;
        else {
            ++failed;
            if (firstWhy.empty()) firstWhy = why;
        }
    }
    static const char* const kWhat[2][4] = {{"Grant technologies", "Revoke technologies", "Block research", "Unblock research"},
                                            {"Unlock designs", "Lock designs", "Block designs", "Unblock designs"}};
    ReportBulk(ok, failed, firstWhy, std::string(kWhat[v][action]) + " for " + CountryName(region));
    ps.knownAt = -1.0;
}

void DrawBulkRow(PageState& ps, int v) {
    const std::vector<int> rows = SelectedInView(ps, v);
    const int n = static_cast<int>(rows.size());
    int knownN = 0, unknownN = 0, blockedN = 0, freeN = 0;
    for (int row : rows) {
        (RowKnown(ps, v, row) ? knownN : unknownN) += 1;
        (RowBlocked(ps, v, row) ? blockedN : freeN) += 1;
    }
    const int region = ps.region;
    std::string whyOwn, whyHarm, whyHost, whySigA, whySigB, whySigLock;
    const bool own = AllowedFor(edits::Rule::Own, region, whyOwn);
    const bool harm = AllowedFor(OwnOrHost(region), region, whyHarm);
    const bool host = AllowedFor(edits::Rule::Host, region, whyHost);
    const bool sigA = v == kViewTech ? SigsOk({"grant_tech"}, whySigA) : SigsOk({"complete_research", "grant_design_techreqs"}, whySigA);
    const bool sigB = v == kViewTech ? SigsOk({"revoke_tech"}, whySigB) : SigsOk({"design_off_known_bitset"}, whySigB);
    const bool sigLock = SigsOk({"revoke_tech", "complete_research"}, whySigLock);

    const char* const labels[2][4] = {{"Grant", "Revoke", "Block", "Unblock"}, {"Unlock", "Lock", "Block", "Unblock"}};
    const std::string countText = n == 0 ? std::string("Nothing selected") : Plural(n, "selected", "selected");
    // Layout: [Select all] count (?) ........ [action buttons]; the actions wrap below when narrow.
    float rightW = 0.0f;
    for (const char* l : labels[v]) rightW += w::ButtonW(l);
    rightW += w::GapSm() * 3.0f;
    const float leftW = w::ButtonW("Select all") + w::GapSm() + ImGui::CalcTextSize(countText.c_str()).x + w::GapSm() + w::HelpW();
    const bool wrap = leftW + w::Gap() + rightW > ImGui::GetContentRegionAvail().x;

    w::BeginButtonRow(1);
    if (w::RowButton("Select all")) {
        for (int row : ps.viewRows[v]) ps.selected[v][static_cast<size_t>(row)] = 1;
    }
    w::EndButtonRow();
    w::SameRow();
    ImGui::AlignTextToFramePadding();
    w::Muted(countText.c_str());
    w::SameRow();
    w::Help("Click a row to select it. Ctrl+click adds or removes a row, Shift+click selects a range. "
            "Actions apply to the selected rows that match the current search and filter.");
    if (wrap) w::VSpace(w::GapSm());
    else ImGui::SameLine();

    const ImGuiID revokeId = ImGui::GetID("##bulk_confirm");
    const std::string none = "Select one or more rows first";
    auto reason = [&](bool any, bool perm, const std::string& permWhy, bool sig, const std::string& sigWhy, const char* noneWhy) {
        if (!sig) return sigWhy;
        if (!perm) return permWhy;
        if (n == 0) return none;
        if (!any) return std::string(noneWhy);
        return std::string();
    };
    const bool aOk = sigA && own && unknownN > 0;
    const bool bOk = sigB && harm && knownN > 0;
    const bool cOk = sigLock && host && freeN > 0;
    const bool dOk = host && blockedN > 0;
    w::BeginButtonRow(4, false, true);
    const char* noneA = v == kViewTech ? "Every selected technology is already known" : "Every selected design is already available";
    const char* noneB = v == kViewTech ? "None of the selected technologies is known" : "None of the selected designs is available";
    if (RowAction(labels[v][0], w::ButtonKind::Primary, aOk, reason(unknownN > 0, own, whyOwn, sigA, whySigA, noneA))) RunBulk(ps, v, 0, rows);
    if (RowAction(labels[v][1], w::ButtonKind::Danger, bOk, reason(knownN > 0, harm, whyHarm, sigB, whySigB, noneB))) ImGui::OpenPopup(revokeId);
    if (RowAction(labels[v][2], w::ButtonKind::Secondary, cOk, reason(freeN > 0, host, whyHost, sigLock, whySigLock, "Every selected row is already blocked")))
        RunBulk(ps, v, 2, rows);
    if (RowAction(labels[v][3], w::ButtonKind::Secondary, dOk, reason(blockedN > 0, host, whyHost, true, std::string(), "None of the selected rows is blocked")))
        RunBulk(ps, v, 3, rows);
    w::EndButtonRow();

    const std::string title = v == kViewTech ? "Revoke technologies" : "Lock designs";
    if (w::BeginDialog("##bulk_confirm", title.c_str())) {
        std::string body;
        if (v == kViewTech)
            body = "Revoke " + Plural(knownN, "technology", "technologies") + " from " + CountryName(region) +
                   "? Technologies that depend on them and unit designs that need them are removed as well. Existing units stay.";
        else
            body = "Lock " + Plural(knownN, "design", "designs") + " for " + CountryName(region) +
                   "? The country can no longer build them until they are unlocked. Existing units stay.";
        w::DialogText(body.c_str());
        if (w::DialogActions(v == kViewTech ? "Revoke" : "Lock", w::ButtonKind::Danger) == w::DialogResult::Confirm) RunBulk(ps, v, 1, rows);
        w::EndDialog();
    }
}

void DrawListCard(PageState& ps) {
    const int v = ps.view;
    w::BeginCard("##tech_list");
    const std::string hint = w::Number(static_cast<double>(ps.viewRows[v].size())) + " shown";
    w::BeginCardHeader(v == kViewTech ? "Technologies" : "Unit designs", hint.c_str());
    w::CardHeaderRight();
    static const char* const kViews[] = {"Technologies", "Unit designs"};
    if (w::Segmented("##view", &ps.view, kViews, 2, false)) ps.viewDirty[ps.view] = true;
    w::EndCardHeader();

    ImGui::PushID(v);
    DrawToolbar(ps, v);
    w::VSpace(w::GapSm());
    DrawTable(ps, v);
    w::VSpace(w::GapSm());
    if (RowCount(ps, v) == 0) {
        w::Caption(v == kViewTech ? "The technology table is empty. It fills once a scenario is loaded."
                                  : "The unit design table is empty. It fills once a scenario is loaded.");
    } else if (ps.viewRows[v].empty()) {
        w::Caption(v == kViewTech ? "No technology matches the search and filter." : "No design matches the search and filter.");
    } else {
        DrawBulkRow(ps, v);
    }
    ImGui::PopID();
    w::EndCard();
}

// ------------------------------------------------------------------ detail card
void RefreshCascade(PageState& ps, int techId) {
    if (ps.cascadeFor == techId) return;
    ps.cascadeFor = techId;
    ps.cascadeTechs = edits::TechDependents(techId);
    ps.cascadeDesigns = edits::DesignsNeedingTech(techId);
}

// Names of the cascade the selected country would actually lose (known techs / available designs).
std::string CascadeText(const PageState& ps, int& lostTechs, int& lostDesigns, std::string& names) {
    lostTechs = lostDesigns = 0;
    names.clear();
    int listed = 0;
    for (int id : ps.cascadeTechs) {
        if (id < 0 || static_cast<size_t>(id) >= ps.techPos.size() || ps.techPos[static_cast<size_t>(id)] < 0) continue;
        const int row = ps.techPos[static_cast<size_t>(id)];
        if (!RowKnown(ps, kViewTech, row)) continue;
        ++lostTechs;
        if (listed++ < kMaxPreviewNames) names += (names.empty() ? "" : "\n") + ps.techs[static_cast<size_t>(row)].name;
    }
    for (int id : ps.cascadeDesigns) {
        if (id < 0 || static_cast<size_t>(id) >= ps.designPos.size() || ps.designPos[static_cast<size_t>(id)] < 0) continue;
        const int row = ps.designPos[static_cast<size_t>(id)];
        if (!RowKnown(ps, kViewDesign, row)) continue;
        ++lostDesigns;
        if (listed++ < kMaxPreviewNames) names += (names.empty() ? "" : "\n") + ps.designs[static_cast<size_t>(row)].name;
    }
    if (listed > kMaxPreviewNames) names += "\nand " + w::Number(listed - kMaxPreviewNames) + " more";
    if (lostTechs == 0 && lostDesigns == 0) return "Nothing else";
    std::string t;
    if (lostTechs > 0) t = Plural(lostTechs, "technology", "technologies");
    if (lostDesigns > 0) t += (t.empty() ? "" : " and ") + Plural(lostDesigns, "unit design", "unit designs");
    return t;
}

void DrawTechDetail(PageState& ps, int row) {
    const TechRow& t = ps.techs[static_cast<size_t>(row)];
    const bool known = RowKnown(ps, kViewTech, row);
    const bool blocked = RowBlocked(ps, kViewTech, row);
    const int region = ps.region;
    RefreshCascade(ps, t.id);
    int lostT = 0, lostD = 0;
    std::string names;
    const std::string cascade = CascadeText(ps, lostT, lostD, names);

    const std::string hint = "Id " + std::to_string(t.id) + (t.level >= 0 ? ", level " + std::to_string(t.level) : std::string());
    w::BeginCardHeader(t.name.c_str(), hint.c_str());
    w::CardHeaderRight();
    if (blocked) {
        w::Badge("Blocked", theme::Warn());
        w::SameRow();
    }
    w::Badge(known ? "Known" : "Not known", known ? theme::Good() : theme::TextMuted());
    w::EndCardHeader();

    w::BeginForm("##tech_detail");
    w::FormText("Country", CountryName(region).c_str());
    const std::string tip = names.empty() ? std::string("Revoking removes only this technology.")
                                          : "Revoking also removes what depends on it:\n" + names;
    w::FormRow("Also revokes", tip.c_str());
    ImGui::AlignTextToFramePadding();
    if (known) ImGui::TextUnformatted(cascade.c_str());
    else w::Muted("Not known, nothing to revoke");
    w::FormRow("Finish Research", "When the country is researching this technology, also complete that research project.");
    w::Toggle("##close", &ps.closeNode);
    w::EndForm();
    w::VSpace(w::Gap());

    std::string whyOwn, whyHarm, whyHost, whySig, whySigR;
    const bool own = AllowedFor(edits::Rule::Own, region, whyOwn);
    const bool harm = AllowedFor(OwnOrHost(region), region, whyHarm);
    const bool host = AllowedFor(edits::Rule::Host, region, whyHost);
    const bool sigG = SigsOk({"grant_tech"}, whySig);
    const bool sigR = SigsOk({"revoke_tech"}, whySigR);
    const std::string whyGrant = !sigG ? whySig : !own ? whyOwn : blocked ? "Research is blocked: unblock it first"
                                                            : known ? "Already known" : std::string();
    const std::string whyRevoke = !sigR ? whySigR : !harm ? whyHarm : !known ? "Not known" : std::string();
    const std::string whyBlock = !sigR ? whySigR : !host ? whyHost : std::string();
    const ImGuiID confirmId = ImGui::GetID("##revoke_one");
    w::BeginButtonRow(3);
    if (RowAction("Grant", w::ButtonKind::Primary, whyGrant.empty(), whyGrant)) {
        std::string why;
        Report(edits::GrantTech(region, t.id, ps.closeNode, &why), why, "Grant " + t.name + " to " + CountryName(region));
        ps.knownAt = -1.0;
    }
    if (RowAction("Revoke", w::ButtonKind::Danger, whyRevoke.empty(), whyRevoke)) ImGui::OpenPopup(confirmId);
    if (RowAction(blocked ? "Unblock research" : "Block research", w::ButtonKind::Secondary, whyBlock.empty(), whyBlock)) {
        std::string why;
        Report(edits::SetResearchLock(region, edits::kResearchLockTech, t.id, !blocked, &why), why,
               (blocked ? "Unblock " : "Block ") + t.name + " for " + CountryName(region));
    }
    w::EndButtonRow();
    if (w::BeginDialog("##revoke_one", "Revoke technology")) {
        std::string body = "Revoke " + t.name + " from " + CountryName(region) + "?";
        if (lostT > 0 || lostD > 0) body += " " + cascade + " that depend on it are removed as well.";
        body += " Existing units stay.";
        w::DialogText(body.c_str());
        if (w::DialogActions("Revoke", w::ButtonKind::Danger) == w::DialogResult::Confirm) {
            std::string why;
            Report(edits::RevokeTech(region, t.id, &why), why, "Revoke " + t.name + " from " + CountryName(region));
            ps.knownAt = -1.0;
        }
        w::EndDialog();
    }
}

void DrawDesignDetail(PageState& ps, int row) {
    const DesignRow& d = ps.designs[static_cast<size_t>(row)];
    const bool known = RowKnown(ps, kViewDesign, row);
    const bool blocked = RowBlocked(ps, kViewDesign, row);
    const int region = ps.region;

    const std::string hint = "Id " + std::to_string(d.id) + ", " + d.type;
    w::BeginCardHeader(d.name.c_str(), hint.c_str());
    w::CardHeaderRight();
    if (blocked) {
        w::Badge("Blocked", theme::Warn());
        w::SameRow();
    }
    w::Badge(known ? "Available" : "Not available", known ? theme::Good() : theme::TextMuted());
    w::EndCardHeader();

    w::BeginForm("##design_detail");
    w::FormText("Country", CountryName(region).c_str());
    w::FormText("Type", d.type);
    w::EndForm();
    w::VSpace(w::Gap());

    std::string whyOwn, whyHarm, whyHost, whySigU, whySigL, whySigB;
    const bool own = AllowedFor(edits::Rule::Own, region, whyOwn);
    const bool harm = AllowedFor(OwnOrHost(region), region, whyHarm);
    const bool host = AllowedFor(edits::Rule::Host, region, whyHost);
    const bool sigU = SigsOk({"complete_research", "grant_design_techreqs"}, whySigU);
    const bool sigL = SigsOk({"design_off_known_bitset"}, whySigL);
    const bool sigB = SigsOk({"complete_research"}, whySigB);
    const std::string whyUnlock = !sigU ? whySigU : !own ? whyOwn : blocked ? "Research is blocked: unblock it first"
                                                             : known ? "Already available" : std::string();
    const std::string whyLock = !sigL ? whySigL : !harm ? whyHarm : !known ? "Not available" : std::string();
    const std::string whyBlock = !sigB ? whySigB : !host ? whyHost : std::string();
    w::BeginButtonRow(3);
    if (RowAction("Unlock", w::ButtonKind::Primary, whyUnlock.empty(), whyUnlock)) {
        std::string why;
        Report(edits::UnlockDesign(region, d.id, &why), why, "Unlock " + d.name + " for " + CountryName(region));
        ps.knownAt = -1.0;
    }
    if (RowAction("Lock", w::ButtonKind::Danger, whyLock.empty(), whyLock)) {
        std::string why;
        Report(edits::LockDesign(region, d.id, &why), why, "Lock " + d.name + " for " + CountryName(region));
        ps.knownAt = -1.0;
    }
    if (RowAction(blocked ? "Unblock research" : "Block research", w::ButtonKind::Secondary, whyBlock.empty(), whyBlock)) {
        std::string why;
        Report(edits::SetResearchLock(region, edits::kResearchLockDesign, d.id, !blocked, &why), why,
               (blocked ? "Unblock " : "Block ") + d.name + " for " + CountryName(region));
    }
    w::EndButtonRow();
}

void DrawDetail(PageState& ps) {
    const int v = ps.view;
    const int row = ps.focus[v];
    w::BeginCard("##tech_detail_card");
    if (row < 0 || static_cast<size_t>(row) >= RowCount(ps, v)) {
        w::CardHeader(v == kViewTech ? "Selected technology" : "Selected design");
        w::Caption(v == kViewTech ? "Select a technology in the table to grant, revoke or block it."
                                  : "Select a design in the table to unlock, lock or block it.");
    } else if (v == kViewTech) {
        DrawTechDetail(ps, row);
    } else {
        DrawDesignDetail(ps, row);
    }
    w::EndCard();
}

// ------------------------------------------------------------------ bulk changes card
void DrawBulkChanges(PageState& ps) {
    const int region = ps.region;
    const std::string country = CountryName(region);
    w::BeginCard("##tech_bulk");
    w::CardHeader("Bulk changes", country.c_str());

    std::string whyOwn, whySig;
    const bool own = AllowedFor(edits::Rule::Own, region, whyOwn);

    // Grant every technology up to a level.
    const float actionW = std::max(w::ButtonW("Grant"), w::ButtonW("Copy"));
    w::BeginForm("##grant_level", actionW);
    w::FormRow("Grant by level", "Grants every technology up to the chosen level, with its prerequisites. Blocked research is skipped.");
    {
        std::vector<std::string> items;
        items.push_back("Every level");
        for (int l = 1; l <= ps.maxLevel; ++l) items.push_back("Up to level " + std::to_string(l));
        const int cur = std::clamp(ps.grantLevel, 0, static_cast<int>(items.size()) - 1);
        if (w::BeginCombo("##level", items[static_cast<size_t>(cur)].c_str())) {
            for (int i = 0; i < static_cast<int>(items.size()); ++i) {
                ImGui::PushID(i);
                if (w::ComboItem(items[static_cast<size_t>(i)].c_str(), i == cur)) ps.grantLevel = i;
                ImGui::PopID();
            }
            w::EndCombo();
        }
    }
    const bool sigG = SigsOk({"grant_tech"}, whySig);
    const std::string whyGrant = !sigG ? whySig : !own ? whyOwn : ps.techs.empty() ? "No technologies loaded" : std::string();
    w::FormAction();
    ImGui::BeginDisabled(!whyGrant.empty());
    const bool grant = w::PrimaryButton("Grant", ImVec2(w::FormActionW(), 0.0f));
    ImGui::EndDisabled();
    DisabledTip(!whyGrant.empty(), whyGrant);
    if (grant) {
        std::string why;
        const std::string what = ps.grantLevel == 0 ? "Grant every technology to " + country
                                                    : "Grant technologies up to level " + std::to_string(ps.grantLevel) + " to " + country;
        Report(edits::GrantTechLevel(region, ps.grantLevel, &why), why, what);
        ps.knownAt = -1.0;
    }
    w::EndForm();

    w::VSpace(w::GapSm());
    w::Divider();
    w::VSpace(w::GapSm());

    // Copy known technology from another country.
    if (ps.copyFrom == region || !game::RegionActive(ps.copyFrom)) ps.copyFrom = 0;
    w::BeginForm("##copy", actionW);
    w::FormRow("Copy from", "Gives this country everything the source country knows. Nothing is removed.");
    CountryPicker("##copy_from", &ps.copyFrom, region);
    std::string whyCopySig;
    const bool sigC = SigsOk({"copy_known_tech"}, whyCopySig);
    const std::string whyCopy = !sigC ? whyCopySig : !own ? whyOwn : ps.copyFrom <= 0 ? "Choose a source country"
                              : (!ps.copyTechs && !ps.copyDesigns && !ps.copyFlags) ? "Choose what to copy" : std::string();
    w::FormAction();
    ImGui::BeginDisabled(!whyCopy.empty());
    const bool copy = w::PrimaryButton("Copy", ImVec2(w::FormActionW(), 0.0f));
    ImGui::EndDisabled();
    DisabledTip(!whyCopy.empty(), whyCopy);
    if (copy) {
        std::string why;
        Report(edits::CopyKnown(ps.copyFrom, region, ps.copyDesigns, ps.copyTechs, ps.copyFlags, &why), why,
               "Copy from " + CountryName(ps.copyFrom) + " to " + country);
        ps.knownAt = -1.0;
    }
    w::FormRow("Technologies");
    w::Toggle("##copy_techs", &ps.copyTechs);
    w::FormRow("Unit designs");
    w::Toggle("##copy_designs", &ps.copyDesigns);
    w::FormRow("Capability flags", "Also merges the source country's capability bit field (country +0x40). Off by default: "
                                   "the meaning of every bit is not mapped yet.");
    w::Toggle("##copy_flags", &ps.copyFlags);
    w::EndForm();
    w::EndCard();
}

// ------------------------------------------------------------------ page
void DrawTech() {
    PageState& ps = St();
    if (!ps.init || !game::RegionActive(ps.region)) {
        ps.init = true;
        const int p = game::PlayerRegion();
        const std::vector<CountryRow>& rows = Countries().rows;
        ps.region = game::RegionActive(p) ? p : (rows.empty() ? 0 : rows.front().index);
        ps.knownAt = -1.0;
    }
    RefreshStatic(ps);
    RefreshCountry(ps, false);
    DrawOverview(ps);
    w::CardGap();
    DrawListCard(ps);
    const int v = ps.view;   // something to show in the detail card from the start: the first row
    if (ps.focus[v] < 0 && !ps.viewRows[v].empty()) {
        const int first = ps.viewRows[v].front();
        ps.focus[v] = ps.anchor[v] = first;
        ps.selected[v][static_cast<size_t>(first)] = 1;
    }
    w::CardGap();
    DrawDetail(ps);
    w::CardGap();
    DrawBulkChanges(ps);
}

bool TechAvailable() { return game::InGame() && game::Caps().tech; }

} // namespace

void RegisterTechPage() {
    RegisterPage(Page{"tech", "Technology", "Game", "Research, technologies and unit designs", &DrawTech, &TechAvailable});
}

} // namespace sc::ui
