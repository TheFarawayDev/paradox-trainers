// Game > Countries (FEATURES_SPEC 2.2): a sortable, searchable country table, then the editor for the
// chosen country: statistics (form grid), treasury (C1), persistent modifiers (C4), stockpiles (C2),
// territory and sovereignty (annex, liberate, puppet, revolt C5) and intelligence (C3).
// Every change is an sc::edits command; nothing here writes game memory.
#include "ui/ui.h"
#include "core/core.h"
#include "game/game.h"
#include "game/edits.h"
#include "game/mods.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

// Shared Game-page helpers (defined in page_game_overview.cpp).
namespace sc::ui::gp {
struct RegionRow {
    int         index = 0;
    uint16_t    cvp = 0;
    std::string name;
};
const std::vector<RegionRow>& Regions();
const std::string& RegionNameCached(int index);
void ReportEdit(bool ok, const std::string& why, const std::string& what);
ImVec4 ApprovalColor(double v01);
bool ContainsNoCase(std::string_view hay, const char* needle);
} // namespace sc::ui::gp

namespace sc::ui {
void RegisterCountriesPage();

namespace {

constexpr double kFillDays = 180.0;   // "Fill" = this many days of current demand (or capacity)
constexpr double kMaxStock = 1e12;    // edits::SetProduct / AddProducts refuse larger values
constexpr double kMaxTreasuryDelta = 1e15;
constexpr int    kListRows = 8;       // visible rows of the country table

// ------------------------------------------------------------------ statistics (CVP fields)
enum class Kind { Money, Percent, Number };
struct FieldDef {
    const char* name;    // CVP descriptor name (verified at runtime with game::FindField; missing ones are hidden)
    const char* label;
    Kind        kind;
    double      min, max;   // value units (Percent: fraction, 1 = 100%)
    const char* help;
};
// DEFCON moved to the Government page (Military posture), which applies the game's war clamp.
constexpr FieldDef kFields[] = {
    {"treasury", "Treasury", Kind::Money, -1e15, 1e15, "Cash reserves of the government."},
    {"civapproval", "Civilian approval", Kind::Percent, 0.0, 1.0, "Public support for the government."},
    {"milapproval", "Military approval", Kind::Percent, 0.0, 1.0, "Support of the armed forces."},
    {"loyalty", "Loyalty", Kind::Percent, 0.0, 1.0, "Population loyalty to the government."},
    {"techlevel", "Tech level", Kind::Number, 0.0, 250.0, "Overall technology level used by the economy and research."},
    {"gdpc", "GDP per capita", Kind::Money, 0.0, 1e7, "Economic output per person."},
    {"inflation", "Inflation", Kind::Percent, -1.0, 10.0, "Annual inflation rate."},
    {"unemployment", "Unemployment", Kind::Percent, 0.0, 1.0, "Share of the workforce without a job."},
    {"nationaldebtgdp", "Debt to GDP", Kind::Percent, 0.0, 10.0, "National debt as a share of GDP."},
    {"creditrating", "Credit rating", Kind::Percent, 0.0, 1.0, "How cheaply the country can borrow."},
    {"literacy", "Literacy", Kind::Percent, 0.0, 1.0, "Share of the population that can read."},
    {"worldintegrity", "World integrity", Kind::Percent, 0.0, 1.0, "Standing in the world community."},
    {"treatyintegrity", "Treaty integrity", Kind::Percent, 0.0, 1.0, "Reputation for keeping treaties."},
};
constexpr int kFieldCount = static_cast<int>(sizeof(kFields) / sizeof(kFields[0]));

// ------------------------------------------------------------------ list columns
enum ColKey { kColName, kColStatus, kColTreasury, kColGdp, kColCiv, kColMil };
constexpr ColKey kWideCols[] = {kColName, kColStatus, kColTreasury, kColGdp, kColCiv, kColMil};
constexpr ColKey kNarrowCols[] = {kColName, kColStatus, kColTreasury, kColCiv};

struct Row {
    int                 index = 0;
    uint16_t            cvp = 0;
    std::string         name;
    game::RegionSummary sum;
    int                 master = 0;
};

struct Draft {
    double value = 0.0;
    bool   dirty = false;
};

struct ModDraft {
    double floor = 0.0;
    float  civ = 0.0f, mil = 0.0f;
    bool   floorDirty = false, civDirty = false, milDirty = false;
};

struct PageState {
    char             filter[96] = {};
    double           at = -1.0;
    std::vector<Row> rows;
    std::vector<int> view;
    bool             viewDirty = true;
    bool             viewWide = true;
    int              edit = 0;

    // editor (values for 'edit', refreshed with the list)
    int                             draftsFor = -1;
    const game::Field*              fieldPtr[kFieldCount] = {};
    bool                            liveOk[kFieldCount] = {};
    double                          live[kFieldCount] = {};
    Draft                           drafts[kFieldCount];
    std::vector<game::ProductState> products;
    std::vector<std::string>        productNames;

    double   addTreasury = 1e9;
    double   addProducts = 1000.0;
    ModDraft mod;

    uint32_t       modsRev = 0xFFFFFFFFu;
    mods::ModState mods;
};

PageState& St() {
    static PageState s;
    return s;
}

const mods::RegionMods* ModsFor(PageState& ps, int region) {
    const uint32_t rev = mods::Revision();
    if (rev != ps.modsRev) {
        ps.mods = mods::Snapshot();
        ps.modsRev = rev;
    }
    return mods::FindRegion(ps.mods, game::RegionCvpId(region));
}

void RefreshModDraft(PageState& ps) {
    const mods::RegionMods* m = ModsFor(ps, ps.edit);
    const game::RegionSummary sum = game::Summary(ps.edit);
    if (!ps.mod.floorDirty) ps.mod.floor = (m && (m->flags & mods::kModTreasuryFloor)) ? m->treasuryFloor : std::max(0.0, sum.treasury);
    const bool frozen = m && (m->flags & mods::kModFreezeApproval);
    if (!ps.mod.civDirty) ps.mod.civ = frozen ? m->civApproval : static_cast<float>(std::clamp(static_cast<double>(sum.civApproval), 0.0, 1.0));
    if (!ps.mod.milDirty) ps.mod.mil = frozen ? m->milApproval : static_cast<float>(std::clamp(static_cast<double>(sum.milApproval), 0.0, 1.0));
}

void RefreshEditorValues(PageState& ps) {
    const uintptr_t rec = game::RegionPtr(ps.edit);
    for (int i = 0; i < kFieldCount; ++i) {
        ps.fieldPtr[i] = game::FindField("CVP", kFields[i].name);
        ps.liveOk[i] = false;
        if (ps.fieldPtr[i] && rec) ps.liveOk[i] = game::ReadField(rec, *ps.fieldPtr[i], 0, ps.live[i]);
        if (!ps.drafts[i].dirty) ps.drafts[i].value = ps.liveOk[i] ? ps.live[i] : 0.0;
    }
    const int pc = std::clamp(game::ProductCount(), 0, 16);
    ps.products.assign(static_cast<size_t>(pc), game::ProductState{0, 0, 0});
    ps.productNames.assign(static_cast<size_t>(pc), std::string());
    for (int p = 0; p < pc; ++p) {
        ps.products[static_cast<size_t>(p)] = game::Product(ps.edit, p);
        ps.productNames[static_cast<size_t>(p)] = game::ProductName(p);
    }
    RefreshModDraft(ps);
}

void ResetDrafts(PageState& ps) {
    for (Draft& d : ps.drafts) d = Draft{};
    ps.mod = ModDraft{};
    ps.draftsFor = ps.edit;
}

void Refresh(PageState& ps, bool force) {
    const double now = NowSeconds();
    if (!force && ps.at >= 0.0 && now - ps.at < 0.5) return;
    ps.at = now;
    const std::vector<gp::RegionRow>& regions = gp::Regions();
    ps.rows.clear();
    ps.rows.reserve(regions.size());
    for (const gp::RegionRow& r : regions) {
        Row row;
        row.index = r.index;
        row.cvp = r.cvp;
        row.name = r.name;
        row.sum = game::Summary(r.index);
        row.master = game::RegionMaster(r.index);
        ps.rows.push_back(std::move(row));
    }
    ps.viewDirty = true;

    // Keep the edited region valid (it may have been annexed).
    bool editOk = false;
    for (const Row& r : ps.rows) editOk = editOk || r.index == ps.edit;
    if (!editOk) {
        const int player = game::PlayerRegion();
        ps.edit = game::RegionActive(player) ? player : (ps.rows.empty() ? 0 : ps.rows.front().index);
    }
    if (ps.draftsFor != ps.edit) ResetDrafts(ps);
    RefreshEditorValues(ps);
}

void SelectRegion(PageState& ps, int index) {
    if (ps.edit == index) return;
    ps.edit = index;
    ResetDrafts(ps);
    RefreshEditorValues(ps);
}

// ------------------------------------------------------------------ small helpers
struct Gate {
    bool        ok = true;
    std::string why;
};

// sigOk: the feature's game functions resolved; then the sync permission (same check as the apply side).
Gate CanEdit(bool sigOk, uint32_t category, edits::Rule rule, int region) {
    Gate g;
    if (!sigOk) {
        g.ok = false;
        g.why = "Unavailable: a game signature for this feature did not resolve (see Tools > Offsets)";
        return g;
    }
    g.ok = edits::Allowed(category, rule, region, &g.why);
    return g;
}

void DisabledTip(const Gate& g) {
    if (!g.ok && !g.why.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", g.why.c_str());
}

bool GatedButton(const char* label, w::ButtonKind kind, float width, const Gate& g, bool enabled = true) {
    ImGui::BeginDisabled(!g.ok || !enabled);
    const bool pressed = w::Button(label, kind, ImVec2(width, 0.0f));
    ImGui::EndDisabled();
    DisabledTip(g);
    return pressed;
}

// Button that asks for confirmation in a kit dialog. Returns true once confirmed.
bool ConfirmButton(const char* label, float width, w::ButtonKind kind, const Gate& g, bool enabled, const char* title,
                   const std::string& body, const char* confirmLabel) {
    ImGui::PushID(label);
    if (GatedButton(label, kind, width, g, enabled)) ImGui::OpenPopup("##confirm");
    bool confirmed = false;
    if (w::BeginDialog("##confirm", title)) {
        w::DialogText(body.c_str());
        if (w::DialogActions(confirmLabel, kind == w::ButtonKind::Danger ? w::ButtonKind::Danger : w::ButtonKind::Primary) ==
            w::DialogResult::Confirm)
            confirmed = true;
        w::EndDialog();
    }
    ImGui::PopID();
    return confirmed;
}

// Card header hint only when title, hint and the right-hand group fit on one line.
const char* HintIfFits(const char* title, const char* hint, float rightW) {
    if (!hint) return nullptr;
    ImGui::PushFont(theme::F().bodyBold);
    const float tw = ImGui::CalcTextSize(title).x;
    ImGui::PopFont();
    ImGui::PushFont(theme::F().small);
    const float hw = ImGui::CalcTextSize(hint).x;
    ImGui::PopFont();
    const float need = tw + w::GapSm() + hw + (rightW > 0.0f ? w::Gap() + rightW : 0.0f);
    return need <= ImGui::GetContentRegionAvail().x ? hint : nullptr;
}

// One action column width for every form on the page, so value columns end on the same x in every card.
float ActW() {
    float wmax = 0.0f;
    for (const char* l : {"Apply", "Add", "Add to all", "Fill all", "Annex", "Liberate", "Make puppet", "Start revolt", "Discover all"})
        wmax = std::max(wmax, w::ButtonW(l));
    return wmax;
}

int Cmp(double a, double b) { return a < b ? -1 : a > b ? 1 : 0; }

std::string PercentText(double v01) { return w::Percent(v01, 0); }

// ------------------------------------------------------------------ country list
void BuildView(PageState& ps, const ImGuiTableSortSpecs* specs, const ColKey* cols, int ncols) {
    ps.view.clear();
    for (size_t i = 0; i < ps.rows.size(); ++i)
        if (gp::ContainsNoCase(ps.rows[i].name, ps.filter)) ps.view.push_back(static_cast<int>(i));
    if (!specs || specs->SpecsCount == 0) return;
    const ImGuiTableColumnSortSpecs& sp = specs->Specs[0];
    if (sp.ColumnIndex < 0 || sp.ColumnIndex >= ncols) return;
    const ColKey key = cols[sp.ColumnIndex];
    const bool asc = sp.SortDirection != ImGuiSortDirection_Descending;
    std::stable_sort(ps.view.begin(), ps.view.end(), [&](int ia, int ib) {
        const Row& a = ps.rows[static_cast<size_t>(ia)];
        const Row& b = ps.rows[static_cast<size_t>(ib)];
        int c = 0;
        switch (key) {
        case kColTreasury: c = Cmp(a.sum.treasury, b.sum.treasury); break;
        case kColGdp: c = Cmp(a.sum.gdp, b.sum.gdp); break;
        case kColCiv: c = Cmp(a.sum.civApproval, b.sum.civApproval); break;
        case kColMil: c = Cmp(a.sum.milApproval, b.sum.milApproval); break;
        default: break;
        }
        if (c == 0) c = _stricmp(a.name.c_str(), b.name.c_str());
        return asc ? c < 0 : c > 0;
    });
}

void DrawStatusCell(const Row& r, int player, int selected) {
    if (r.index == player) w::Badge("You", theme::Accent());
    else if (r.master > 0) {
        w::Badge("Puppet", theme::Warn());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Puppet of %s", gp::RegionNameCached(r.master).c_str());
    } else if (r.index == selected) w::Badge("Selected", theme::Info());
    else w::CellText("-", theme::TextMuted());
}

void DrawList(PageState& ps) {
    const int player = game::PlayerRegion();
    const int selected = game::SelectedRegion();
    w::BeginCard("##country_list");
    const float searchW = std::min(w::Px(220), std::floor(ImGui::GetContentRegionAvail().x * 0.4f));
    const bool showMine = player > 0 && game::RegionActive(player);
    const float rightW = searchW + (showMine ? w::GapSm() + w::ButtonW("My country") : 0.0f);
    char hint[48];
    std::snprintf(hint, sizeof(hint), "%d active", static_cast<int>(ps.rows.size()));
    w::BeginCardHeader("Countries", HintIfFits("Countries", hint, rightW));
    w::CardHeaderRight();
    ImGui::SetNextItemWidth(searchW);
    if (w::SearchBox("##country_search", ps.filter, sizeof(ps.filter), "Search countries")) ps.viewDirty = true;
    if (showMine) {
        w::SameRow();
        ImGui::BeginDisabled(ps.edit == player);
        if (w::SecondaryButton("My country")) SelectRegion(ps, player);
        ImGui::EndDisabled();
    }
    w::EndCardHeader();

    if (ps.rows.empty()) {
        w::EmptyState("No countries", "Active countries appear once a scenario has finished loading.");
        w::EndCard();
        return;
    }

    const bool wide = ImGui::GetContentRegionAvail().x >= w::Px(600);
    const ColKey* cols = wide ? kWideCols : kNarrowCols;
    const int ncols = wide ? static_cast<int>(std::size(kWideCols)) : static_cast<int>(std::size(kNarrowCols));
    if (wide != ps.viewWide) {
        ps.viewWide = wide;
        ps.viewDirty = true;
    }
    const float rowH = w::Px(28);
    const float height = rowH * static_cast<float>(kListRows + 1) + 2.0f;
    if (w::BeginTable(wide ? "##countries_wide" : "##countries_narrow", ncols, ImGuiTableFlags_Sortable, height, true)) {
        for (int c = 0; c < ncols; ++c) {
            switch (cols[c]) {
            case kColName: w::TableColumn("Country", -2.2f, w::Align::Left, ImGuiTableColumnFlags_DefaultSort); break;
            case kColStatus: w::TableColumn("Status", w::Px(76), w::Align::Left, ImGuiTableColumnFlags_NoSort); break;
            case kColTreasury: w::TableColumn("Treasury", -1.0f, w::Align::Right, ImGuiTableColumnFlags_PreferSortDescending); break;
            case kColGdp: w::TableColumn("GDP", -1.0f, w::Align::Right, ImGuiTableColumnFlags_PreferSortDescending); break;
            case kColCiv: w::TableColumn("Civilian approval", -1.0f, w::Align::Right, ImGuiTableColumnFlags_PreferSortDescending); break;
            case kColMil: w::TableColumn("Military approval", -1.0f, w::Align::Right, ImGuiTableColumnFlags_PreferSortDescending); break;
            }
        }
        w::TableHeaders();
        ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs();
        if (ps.viewDirty || (specs && specs->SpecsDirty)) {
            BuildView(ps, specs, cols, ncols);
            ps.viewDirty = false;
            if (specs) specs->SpecsDirty = false;
        }
        const float lineH = rowH - w::Px(w::tok::kSpace2);
        ImGuiListClipper clip;
        clip.Begin(static_cast<int>(ps.view.size()), rowH);
        while (clip.Step()) {
            for (int vi = clip.DisplayStart; vi < clip.DisplayEnd; ++vi) {
                const Row& r = ps.rows[static_cast<size_t>(ps.view[static_cast<size_t>(vi)])];
                ImGui::PushID(r.index);
                w::TableRow();
                for (int c = 0; c < ncols; ++c) {
                    ImGui::TableNextColumn();
                    switch (cols[c]) {
                    case kColName: {
                        const ImVec2 cell = ImGui::GetCursorScreenPos();
                        if (ImGui::Selectable("##row", ps.edit == r.index, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap,
                                              ImVec2(0.0f, lineH)))
                            SelectRegion(ps, r.index);
                        ImGui::SetCursorScreenPos(cell);
                        w::CellText(r.name.c_str());
                        break;
                    }
                    case kColStatus: DrawStatusCell(r, player, selected); break;
                    case kColTreasury: w::CellMono(w::Money(r.sum.treasury).c_str(), r.sum.treasury < 0 ? theme::Bad() : theme::Text()); break;
                    case kColGdp: w::CellMono(w::Money(r.sum.gdp).c_str(), theme::TextMuted()); break;
                    case kColCiv: w::CellMono(PercentText(r.sum.civApproval).c_str(), gp::ApprovalColor(r.sum.civApproval)); break;
                    case kColMil: w::CellMono(PercentText(r.sum.milApproval).c_str(), gp::ApprovalColor(r.sum.milApproval)); break;
                    }
                }
                ImGui::PopID();
            }
        }
        w::EndTable();
    }
    if (ps.view.empty()) {
        w::VSpace(w::GapSm());
        w::Caption("No country matches the search.");
    }
    w::EndCard();
}

// ------------------------------------------------------------------ statistics
std::string FormatValue(const FieldDef& f, double v) {
    switch (f.kind) {
    case Kind::Money: return w::Money(v);
    case Kind::Percent: return w::Percent(v, 1);
    case Kind::Number: return w::Fixed(v, 2);
    }
    return "-";
}

void FieldInput(const FieldDef& f, Draft& d) {
    switch (f.kind) {
    case Kind::Money: {
        double v = d.value;
        if (w::InputMoney("##v", &v)) {
            d.value = std::clamp(v, f.min, f.max);
            d.dirty = true;
        }
        break;
    }
    case Kind::Percent: {
        int pct = static_cast<int>(std::lround(d.value * 100.0));
        if (w::SliderInt("##v", &pct, static_cast<int>(f.min * 100.0), static_cast<int>(f.max * 100.0), "%")) {
            d.value = pct / 100.0;
            d.dirty = true;
        }
        break;
    }
    case Kind::Number: {
        double v = d.value;
        if (w::InputNumber("##v", &v, 2, f.min, f.max)) {
            d.value = v;
            d.dirty = true;
        }
        break;
    }
    }
}

void ApplyField(PageState& ps, int i) {
    const FieldDef& f = kFields[i];
    std::string why;
    const bool ok = edits::SetRegionField(ps.edit, f.name, 0, ps.drafts[i].value, &why);
    gp::ReportEdit(ok, why, std::string(f.label) + " of " + gp::RegionNameCached(ps.edit) + " set to " + FormatValue(f, ps.drafts[i].value));
    if (ok) ps.drafts[i].dirty = false;
}

void StatRow(PageState& ps, int i, const Gate& g) {
    const FieldDef& f = kFields[i];
    ImGui::PushID(i);
    w::FormRow(f.label, f.help);
    ImGui::BeginDisabled(!g.ok || !ps.liveOk[i]);
    FieldInput(f, ps.drafts[i]);
    ImGui::EndDisabled();
    DisabledTip(g);
    w::FormAction();
    const bool dirty = ps.drafts[i].dirty;
    if (GatedButton("Apply", dirty ? w::ButtonKind::Primary : w::ButtonKind::Secondary, w::FormActionW(), g, dirty)) ApplyField(ps, i);
    ImGui::PopID();
}

void DrawStatistics(PageState& ps) {
    const int player = game::PlayerRegion();
    const int master = game::RegionMaster(ps.edit);
    const Gate g = CanEdit(true, edits::kCatCountries, edits::Rule::Own, ps.edit);

    w::BeginCard("##stats");
    w::BeginCardHeader(gp::RegionNameCached(ps.edit).c_str(), nullptr);
    if (ps.edit == player) w::Badge("Your country", theme::Accent());
    else if (master > 0) {
        w::Badge("Puppet", theme::Warn());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Puppet of %s", gp::RegionNameCached(master).c_str());
    }
    w::EndCardHeader();

    int shownIdx[kFieldCount];
    int shown = 0, dirty = 0;
    for (int i = 0; i < kFieldCount; ++i) {
        if (!ps.fieldPtr[i]) continue;   // not in this build's descriptor table: hide
        shownIdx[shown++] = i;
        dirty += ps.drafts[i].dirty ? 1 : 0;
    }
    if (shown == 0) {
        w::Caption("None of the known statistics exist in this game build's field table. Use Tools > Fields for raw access.");
        w::EndCard();
        return;
    }

    const float applyW = ActW();
    const bool twoCols = ImGui::GetContentRegionAvail().x >= w::Px(880);
    if (twoCols && w::BeginColumns("##stat_cols", 2)) {
        const int half = (shown + 1) / 2;
        for (int c = 0; c < 2; ++c) {
            w::NextColumn();
            w::BeginForm(c == 0 ? "##stat_form_a" : "##stat_form_b", applyW);
            for (int k = c * half; k < std::min(shown, (c + 1) * half); ++k) StatRow(ps, shownIdx[k], g);
            w::EndForm();
        }
        w::EndColumns();
    } else {
        w::BeginForm("##stat_form", applyW);
        for (int k = 0; k < shown; ++k) StatRow(ps, shownIdx[k], g);
        w::EndForm();
    }

    w::VSpace(w::Gap());
    char applyAll[48];
    if (dirty > 0) std::snprintf(applyAll, sizeof(applyAll), "Apply all (%d)###applyall", dirty);   // stable id while the count changes
    else std::snprintf(applyAll, sizeof(applyAll), "Apply all###applyall");
    w::BeginButtonRow(2, false, true);
    ImGui::BeginDisabled(dirty == 0);
    if (w::RowButton("Discard changes")) {
        for (Draft& d : ps.drafts) d.dirty = false;
        RefreshEditorValues(ps);
    }
    ImGui::EndDisabled();
    ImGui::BeginDisabled(dirty == 0 || !g.ok);
    if (w::RowButton(applyAll, w::ButtonKind::Primary))
        for (int k = 0; k < shown; ++k)
            if (ps.drafts[shownIdx[k]].dirty) ApplyField(ps, shownIdx[k]);
    ImGui::EndDisabled();
    DisabledTip(g);
    w::EndButtonRow();
    w::EndCard();
}

// ------------------------------------------------------------------ treasury (C1)
void AddTreasury(PageState& ps, double amount) {
    std::string why;
    const bool ok = edits::AddTreasury(ps.edit, amount, &why);
    const std::string name = gp::RegionNameCached(ps.edit);
    gp::ReportEdit(ok, why, amount >= 0 ? "Added " + w::Money(amount) + " to the treasury of " + name
                                        : "Removed " + w::Money(-amount) + " from the treasury of " + name);
}

void DrawTreasury(PageState& ps, const Row* row) {
    const bool sig = sigs::Ok("off_treasury") || game::FindField("CVP", "treasury") != nullptr;
    const Gate g = CanEdit(sig, edits::kCatCountries, edits::Rule::Own, ps.edit);
    w::BeginCard("##treasury");
    w::CardHeader("Treasury", HintIfFits("Treasury", "add or remove funds", 0.0f));
    w::BeginForm("##treasury_form", ActW());
    const double cur = row ? row->sum.treasury : 0.0;
    w::FormText("Current", w::Money(cur).c_str(), cur < 0 ? theme::Bad() : ImVec4(0, 0, 0, 0));
    w::FormRow("Amount", "Accepts 1.5B, 200M or 12,000. A negative amount removes funds.");
    ImGui::BeginDisabled(!g.ok);
    double v = ps.addTreasury;
    if (w::InputMoney("##add_amount", &v)) ps.addTreasury = std::clamp(v, -kMaxTreasuryDelta, kMaxTreasuryDelta);
    ImGui::EndDisabled();
    DisabledTip(g);
    w::FormAction();
    if (GatedButton("Add", w::ButtonKind::Primary, w::FormActionW(), g, ps.addTreasury != 0.0)) AddTreasury(ps, ps.addTreasury);
    w::FormRow("Quick add");
    ImGui::BeginDisabled(!g.ok);
    w::BeginButtonRow(3, true);
    if (w::RowButton("Add $1B")) AddTreasury(ps, 1e9);
    if (w::RowButton("Add $10B")) AddTreasury(ps, 1e10);
    if (w::RowButton("Add $100B")) AddTreasury(ps, 1e11);
    w::EndButtonRow();
    ImGui::EndDisabled();
    DisabledTip(g);
    w::EndForm();
    w::EndCard();
}

// ------------------------------------------------------------------ persistent modifiers (C4)
void SendModFlag(PageState& ps, uint32_t flag, bool on, const char* what) {
    std::string why;
    const bool ok = edits::SetRegionMods(ps.edit, on ? flag : 0u, on ? 0u : flag, &why);
    gp::ReportEdit(ok, why, std::string(what) + (on ? " enabled for " : " disabled for ") + gp::RegionNameCached(ps.edit));
}

bool SendModValue(PageState& ps, int which, double value, const std::string& what) {
    std::string why;
    const bool ok = edits::SetRegionModValue(ps.edit, which, value, &why);
    gp::ReportEdit(ok, why, what);
    return ok;
}

void DrawModifiers(PageState& ps) {
    RefreshModDraft(ps);
    const mods::RegionMods* m = ModsFor(ps, ps.edit);
    const uint32_t flags = m ? m->flags : 0u;
    const Gate g = CanEdit(true, edits::kCatModifiers, edits::Rule::Own, ps.edit);
    const std::string name = gp::RegionNameCached(ps.edit);

    w::BeginCard("##modifiers");
    w::CardHeader("Country modifiers", HintIfFits("Country modifiers", "persistent, kept across days", 0.0f));
    w::BeginForm("##mod_form", ActW());

    // Infinite money: treasury floor
    bool floorOn = (flags & mods::kModTreasuryFloor) != 0;
    w::FormRow("Infinite Money", "Each day the treasury is raised back to the floor when it has fallen below it.");
    ImGui::BeginDisabled(!g.ok);
    if (w::Toggle("Keep the treasury at or above the floor", &floorOn)) {
        if (floorOn && (ps.mod.floorDirty || !m || m->treasuryFloor != ps.mod.floor)) {
            if (SendModValue(ps, edits::kModValTreasuryFloor, ps.mod.floor, "Treasury floor of " + name + " set to " + w::Money(ps.mod.floor)))
                ps.mod.floorDirty = false;
        }
        SendModFlag(ps, mods::kModTreasuryFloor, floorOn, "Infinite Money");
    }
    ImGui::EndDisabled();
    DisabledTip(g);
    w::FormRow("Treasury floor");
    ImGui::BeginDisabled(!g.ok);
    double floor = ps.mod.floor;
    if (w::InputMoney("##floor", &floor)) {
        ps.mod.floor = std::clamp(floor, 0.0, 1e15);
        ps.mod.floorDirty = true;
    }
    ImGui::EndDisabled();
    DisabledTip(g);
    w::FormAction();
    ImGui::PushID("floor");
    if (GatedButton("Apply", ps.mod.floorDirty ? w::ButtonKind::Primary : w::ButtonKind::Secondary, w::FormActionW(), g, ps.mod.floorDirty) &&
        SendModValue(ps, edits::kModValTreasuryFloor, ps.mod.floor, "Treasury floor of " + name + " set to " + w::Money(ps.mod.floor)))
        ps.mod.floorDirty = false;
    ImGui::PopID();

    // Freeze approval
    bool freezeOn = (flags & mods::kModFreezeApproval) != 0;
    w::FormRow("Freeze Approval", "Each day civilian and military approval are set back to the values below.");
    ImGui::BeginDisabled(!g.ok);
    if (w::Toggle("Hold approval at these values", &freezeOn)) {
        if (freezeOn) {
            // Send the values first so the first enforced day already uses them.
            SendModValue(ps, edits::kModValCivApproval, ps.mod.civ, "Frozen civilian approval of " + name + " set to " + w::Percent(ps.mod.civ));
            SendModValue(ps, edits::kModValMilApproval, ps.mod.mil, "Frozen military approval of " + name + " set to " + w::Percent(ps.mod.mil));
            ps.mod.civDirty = ps.mod.milDirty = false;
        }
        SendModFlag(ps, mods::kModFreezeApproval, freezeOn, "Freeze Approval");
    }
    ImGui::EndDisabled();
    DisabledTip(g);
    struct ApprovalRow {
        const char* label;
        const char* id;
        float*      value;
        bool*       dirty;
        int         which;
        const char* what;
    };
    const ApprovalRow rows[] = {
        {"Civilian approval", "##civ", &ps.mod.civ, &ps.mod.civDirty, edits::kModValCivApproval, "Frozen civilian approval"},
        {"Military approval", "##mil", &ps.mod.mil, &ps.mod.milDirty, edits::kModValMilApproval, "Frozen military approval"},
    };
    for (const ApprovalRow& r : rows) {
        ImGui::PushID(r.id);
        w::FormRow(r.label);
        ImGui::BeginDisabled(!g.ok);
        int pct = static_cast<int>(std::lround(*r.value * 100.0f));
        if (w::SliderInt(r.id, &pct, 0, 100, "%")) {
            *r.value = static_cast<float>(pct) / 100.0f;
            *r.dirty = true;
        }
        ImGui::EndDisabled();
        DisabledTip(g);
        w::FormAction();
        if (GatedButton("Apply", *r.dirty ? w::ButtonKind::Primary : w::ButtonKind::Secondary, w::FormActionW(), g, *r.dirty) &&
            SendModValue(ps, r.which, *r.value, std::string(r.what) + " of " + name + " set to " + w::Percent(*r.value)))
            *r.dirty = false;
        ImGui::PopID();
    }
    w::EndForm();
    w::EndCard();
}

// ------------------------------------------------------------------ stockpiles (C2 + set / fill)
void SetStock(PageState& ps, int p, double value) {
    std::string why;
    const bool ok = edits::SetProduct(ps.edit, p, 0, value, &why);
    gp::ReportEdit(ok, why, ps.productNames[static_cast<size_t>(p)] + " stock of " + gp::RegionNameCached(ps.edit) + " set to " + w::Number(value));
}

double FillTarget(const game::ProductState& s) {
    const double perDay = s.demand > 0 ? s.demand : s.capacity;
    return std::clamp(perDay * kFillDays, s.stock, std::max(s.stock, kMaxStock));
}

void DrawProducts(PageState& ps) {
    const Gate gSet = CanEdit(true, edits::kCatCountries, edits::Rule::Own, ps.edit);
    const Gate gAdd = CanEdit(sigs::Ok("wmdata_ptr"), edits::kCatCountries, edits::Rule::Own, ps.edit);
    w::BeginCard("##products");
    w::BeginCardHeader("Stockpiles", HintIfFits("Stockpiles", "stock, capacity and daily demand", w::HelpW()));
    w::CardHeaderRight();
    w::Help("Fill raises a stockpile to 180 days of current demand, or of capacity when there is no demand. "
            "Type a value into New stock and press Enter to set it exactly.");
    w::EndCardHeader();
    if (ps.products.empty()) {
        w::Caption("Product data is unavailable in this game build.");
        w::EndCard();
        return;
    }
    const bool wide = ImGui::GetContentRegionAvail().x >= w::Px(560);
    const float fillW = w::ButtonW("Fill");
    if (w::BeginTable(wide ? "##prod_wide" : "##prod_narrow", wide ? 6 : 5)) {
        w::TableColumn("Product", -1.2f);
        w::TableColumn("Stock", -1.0f, w::Align::Right);
        if (wide) w::TableColumn("Capacity", -0.9f, w::Align::Right);
        w::TableColumn("Demand", -0.9f, w::Align::Right);
        w::TableColumn("New stock", -1.2f, w::Align::Right);
        w::TableColumn("##fill", fillW);
        w::TableHeaders();
        for (size_t p = 0; p < ps.products.size(); ++p) {
            if (ps.productNames[p].empty()) continue;
            const game::ProductState& s = ps.products[p];
            ImGui::PushID(static_cast<int>(p));
            w::TableRow();
            ImGui::TableNextColumn();
            w::CellText(ps.productNames[p].c_str());
            ImGui::TableNextColumn();
            const bool low = s.demand > 0 && s.stock < s.demand * 7.0;
            w::CellMono(w::Number(s.stock).c_str(), s.stock < 0 ? theme::Bad() : low ? theme::Warn() : theme::Text());
            if (ImGui::IsItemHovered()) {
                if (s.demand > 0) ImGui::SetTooltip("%s days of demand", w::Number(s.stock / s.demand).c_str());
                else ImGui::SetTooltip("No current demand");
            }
            if (wide) {
                ImGui::TableNextColumn();
                w::CellMono(w::Number(s.capacity).c_str(), theme::TextMuted());
            }
            ImGui::TableNextColumn();
            w::CellMono(w::Number(s.demand).c_str(), theme::TextMuted());
            ImGui::TableNextColumn();
            double v = std::round(s.stock);
            ImGui::BeginDisabled(!gSet.ok);
            if (w::CellInputNumber("##stock", &v, 0, 0.0, kMaxStock) && std::fabs(v - s.stock) >= 0.5) SetStock(ps, static_cast<int>(p), v);
            ImGui::EndDisabled();
            DisabledTip(gSet);
            ImGui::TableNextColumn();
            const double target = FillTarget(s);
            if (GatedButton("Fill", w::ButtonKind::Secondary, -FLT_MIN, gSet, target > s.stock)) SetStock(ps, static_cast<int>(p), target);
            if (gSet.ok && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                if (target <= s.stock) ImGui::SetTooltip("Already holds at least 180 days of demand");
                else ImGui::SetTooltip("Set the stock to %s", w::Number(target).c_str());
            }
            ImGui::PopID();
        }
        w::EndTable();
    }

    w::VSpace(w::Gap());
    w::BeginForm("##prod_add", ActW());
    w::FormRow("Every product", "Adds this amount to every traded product. A negative amount removes stock; stocks never go below zero.");
    ImGui::BeginDisabled(!gAdd.ok);
    double amount = ps.addProducts;
    if (w::InputNumber("##add_all", &amount, 0, -kMaxStock, kMaxStock)) ps.addProducts = amount;
    ImGui::EndDisabled();
    DisabledTip(gAdd);
    w::FormAction();
    if (GatedButton("Add to all", w::ButtonKind::Primary, w::FormActionW(), gAdd, ps.addProducts != 0.0)) {
        std::string why;
        const bool ok = edits::AddProducts(ps.edit, -1, static_cast<float>(ps.addProducts), &why);
        const std::string name = gp::RegionNameCached(ps.edit);
        gp::ReportEdit(ok, why, ps.addProducts >= 0 ? "Added " + w::Number(ps.addProducts) + " of every product to " + name
                                                    : "Removed " + w::Number(-ps.addProducts) + " of every product from " + name);
    }
    w::FormRow("Fill Every Stockpile");
    w::Muted("180 days of demand");
    w::FormAction();
    int fillable = 0;
    for (size_t p = 0; p < ps.products.size(); ++p)
        if (!ps.productNames[p].empty() && FillTarget(ps.products[p]) > ps.products[p].stock) ++fillable;
    if (ConfirmButton("Fill all", w::FormActionW(), w::ButtonKind::Secondary, gSet, fillable > 0, "Fill every stockpile?",
                      "Every stockpile of " + gp::RegionNameCached(ps.edit) + " is raised to 180 days of its current demand.", "Fill all")) {
        int queued = 0, failed = 0;
        std::string why, lastWhy;
        for (size_t p = 0; p < ps.products.size(); ++p) {
            if (ps.productNames[p].empty()) continue;
            const double target = FillTarget(ps.products[p]);
            if (target <= ps.products[p].stock) continue;
            if (edits::SetProduct(ps.edit, static_cast<int>(p), 0, target, &why)) ++queued;
            else {
                ++failed;
                lastWhy = why;
            }
        }
        if (failed && queued)
            Toast(ToastKind::Warning, "%d stockpile%s filled, %d refused: %s", queued, queued == 1 ? "" : "s", failed, lastWhy.c_str());
        else if (failed) Toast(ToastKind::Error, "%d stockpile edit%s refused: %s", failed, failed == 1 ? "" : "s", lastWhy.c_str());
        else if (queued) gp::ReportEdit(true, "", "Filled " + std::to_string(queued) + " stockpiles of " + gp::RegionNameCached(ps.edit));
        else Toast(ToastKind::Info, "Every stockpile is already full");
    }
    w::EndForm();
    w::EndCard();
}

// ------------------------------------------------------------------ territory and sovereignty (+ C5 revolt)
void DrawTerritory(PageState& ps) {
    const int target = ps.edit;
    const int player = game::PlayerRegion();
    const std::string tName = gp::RegionNameCached(target);
    const std::string pName = player > 0 ? gp::RegionNameCached(player) : std::string("your country");
    const int master = game::RegionMaster(target);
    const bool other = target != player && player > 0;

    w::BeginCard("##territory");
    w::CardHeader("Territory and sovereignty", HintIfFits("Territory and sovereignty", "asks for confirmation", 0.0f));
    const float actW = ActW();
    w::BeginForm("##territory_form", actW);

    const Gate gAnnex = CanEdit(sigs::Ok("set_hex_owner") && game::Caps().map, edits::kCatCountries, edits::Rule::Host, target);
    w::FormRow("Annex", "Every hex of the country becomes yours. The country will most likely cease to exist.");
    w::Muted(other ? ("Into " + pName).c_str() : "Choose another country");
    w::FormAction();
    if (ConfirmButton("Annex", actW, w::ButtonKind::Danger, gAnnex, other, "Annex country?",
                      "Every hex owned by " + tName + " becomes part of " + pName + ". " + tName + " will most likely cease to exist.",
                      "Annex")) {
        std::string why;
        gp::ReportEdit(edits::Annex(player, target, &why), why, tName + " annexed into " + pName);
    }

    const Gate gLib = CanEdit(sigs::Ok("liberate"), edits::kCatCountries, edits::Rule::Host, target);
    w::FormRow("Liberate", "Experimental: the game function's extra arguments were only partly identified.");
    w::Muted(master > 0 ? ("Release from " + gp::RegionNameCached(master)).c_str() : "Already independent");
    w::FormAction();
    if (ConfirmButton("Liberate", actW, w::ButtonKind::Danger, gLib, master > 0, "Liberate country?",
                      "Release " + tName + " from " + (master > 0 ? gp::RegionNameCached(master) : std::string("its master")) +
                          " so it becomes independent.",
                      "Liberate")) {
        std::string why;
        gp::ReportEdit(edits::Liberate(target, &why), why, tName + " liberated");
    }

    const Gate gCol = CanEdit(sigs::Ok("colonize"), edits::kCatCountries, edits::Rule::Host, target);
    w::FormRow("Make puppet", "Uses the game's own colonize action.");
    w::Muted(!other ? "Choose another country" : master == player ? "Already your puppet" : ("Puppet of " + pName).c_str());
    w::FormAction();
    if (ConfirmButton("Make puppet", actW, w::ButtonKind::Danger, gCol, other && master != player, "Make puppet?",
                      tName + " becomes a colony (puppet) of " + pName + ".", "Make puppet")) {
        std::string why;
        gp::ReportEdit(edits::Colonize(player, target, &why), why, tName + " made a puppet of " + pName);
    }

    const Gate gRev = CanEdit(sigs::Ok("revolt") && sigs::Ok("cmd_c6_set_rebel") && sigs::Ok("declare_war"), edits::kCatCountries,
                              edits::Rule::Host, target);
    w::FormRow("Revolt", "Experimental: spawns a rebel country around the capital, which declares war at once.");
    w::Muted("Rebels rise around the capital");
    w::FormAction();
    if (ConfirmButton("Start revolt", actW, w::ButtonKind::Danger, gRev, true, "Start a revolt?",
                      "A rebel country rises around the capital of " + tName + " and declares war on it. This cannot be undone.",
                      "Start revolt")) {
        std::string why;
        gp::ReportEdit(edits::Revolt(target, &why), why, "Revolt started in " + tName);
    }
    w::EndForm();
    w::EndCard();
}

// ------------------------------------------------------------------ intelligence (C3)
void DrawIntelligence(PageState& ps) {
    const Gate g = CanEdit(sigs::Ok("game_new") && sigs::Ok("off_treaty_bitsets"), edits::kCatCountries, edits::Rule::Own, ps.edit);
    w::BeginCard("##intel");
    w::CardHeader("Intelligence");
    w::BeginForm("##intel_form", ActW());
    w::FormRow("Known countries", "Marks every country as discovered and known, like the game's developer cheat.");
    w::Muted("Make every country known");
    w::FormAction();
    if (GatedButton("Discover all", w::ButtonKind::Primary, w::FormActionW(), g)) {
        std::string why;
        gp::ReportEdit(edits::RevealRegions(ps.edit, &why), why, "Every country is now known to " + gp::RegionNameCached(ps.edit));
    }
    w::EndForm();
    w::EndCard();
}

// ------------------------------------------------------------------ page
void DrawCountries() {
    PageState& ps = St();
    Refresh(ps, false);

    DrawList(ps);
    w::CardGap();
    if (ps.edit <= 0 || !game::RegionActive(ps.edit)) {
        w::EmptyState("No country selected", "Pick a country in the table to edit it.");
        return;
    }
    const Row* row = nullptr;
    for (const Row& r : ps.rows)
        if (r.index == ps.edit) row = &r;

    DrawStatistics(ps);
    w::CardGap();
    DrawTreasury(ps, row);
    w::CardGap();
    DrawModifiers(ps);
    w::CardGap();
    DrawProducts(ps);
    w::CardGap();
    DrawTerritory(ps);
    w::CardGap();
    DrawIntelligence(ps);
}

bool CountriesAvailable() { return game::InGame() && game::Caps().read; }

} // namespace

void RegisterCountriesPage() {
    RegisterPage(Page{"countries", "Countries", "Game", "Treasury, resources and statistics per country", &DrawCountries, &CountriesAvailable});
}

} // namespace sc::ui
