// Nation > Diplomacy (FEATURES_SPEC 2.3). A pair of countries (A, B) is picked once at the top; every
// card below acts on that pair:
//   Relations        diplomatic / civilian relations and war justification (both directions), presets, locks
//   Treaties         force any treaty on or off, cancel treaties the game's way (penalties, offers)
//   War and peace    declare war, peace / ceasefire / end the war, sanctions, war justification change
//   World standing   treaty and world integrity of country A, World Market membership
//   Protections      war protection, relation locks (host)
//   Global           world peace, mass war, AI accepts every offer (host)
//   World opinion    every country's relations with you (queued in small batches)
// Every change goes through sc::edits (synchronised, permission checked on both sides). Controls the
// local player may not use are disabled with the reason as tooltip.
#include "ui/ui.h"
#include "core/core.h"
#include "game/game.h"
#include "game/edits.h"
#include "game/mods.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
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
bool ContainsNoCase(std::string_view hay, const char* needle);
} // namespace sc::ui::gp

namespace sc::ui {
void RegisterDiplomacyPage();

namespace {

using edits::Rule;

// ---------------------------------------------------------------- relation kinds
struct KindDef {
    const char* label;
    float       min, max;
    float       love, hate;
};
constexpr KindDef kKinds[3] = {
    {"Diplomatic", -1.0f, 1.0f, 1.0f, -1.0f},
    {"Civilian", -1.0f, 1.0f, 1.0f, -1.0f},
    {"War justification", 0.0f, 1.5f, 0.0f, 1.0f},
};
constexpr const char* kKindsHelp =
    "Diplomatic: how the governments regard each other, -1 hostile to +1 allied; drives treaty acceptance.\n"
    "Civilian: how the population regards the other country, -1 to +1.\n"
    "War justification: how justified a war against the other country would be, 0 none; above 1 a war costs "
    "little world standing.";

const char* const kPeaceKinds[] = {"Peace treaty", "Ceasefire", "End the war only"};
const char* const kMassWarModes[] = {"Every country attacks it", "It attacks every country"};

// ---------------------------------------------------------------- state
struct BulkJob {
    bool             active = false;
    bool             love = true;
    int              target = 0;
    std::vector<int> regions;
    size_t           pos = 0;
    int              kind = 0;         // next relation kind (0..2) for regions[pos]
    int              retries = 0;      // consecutive refusals of the current edit
    double           retryAt = 0.0;    // back-off: do not submit before this time
    int              queued = 0, failed = 0;
    std::string      lastWhy;
};

struct PageState {
    bool   init = false;
    int    a = 0, b = 0;
    bool   symmetric = true;
    double at = -1.0;
    float  ab[3] = {}, ba[3] = {};
    bool   warAB = false, warBA = false;
    int    draftA = -1, draftB = -1;
    float  draft[3] = {};
    bool   dirty[3] = {};
    // Treaties
    char   treatyFilter[64] = {};
    bool   treatyMutual = true, treatySilent = true, treatyPackaged = false, treatyEffects = false;
    int    cancelPick = 0;   // 0 = every treaty, else index + 1 into Treaties()
    bool   cancelNoPenalty = false, cancelClear = true;
    // War and peace
    bool   warNoPenalty = false;
    int    peaceKind = edits::kPeaceTreaty;
    double wjDelta = 0.1;
    // Standing (country A)
    int    standingFor = -1;
    float  standing[3] = {};
    bool   standingDirty[3] = {};
    // Global
    int    peaceExcept = 0, massTarget = 0, massMode = edits::kMassWarOnTarget;
    BulkJob job;
};

PageState& St() {
    static PageState s;
    return s;
}

char g_pickFilter[64] = {};

// ---------------------------------------------------------------- helpers
const std::string& Name(int region) { return gp::RegionNameCached(region); }

int FirstOther(int notThis) {
    for (const gp::RegionRow& r : gp::Regions())
        if (r.index != notThis) return r.index;
    return 0;
}

bool SigEither(const char* a, const char* b = nullptr) { return sigs::Ok(a) || (b && sigs::Ok(b)); }

// Permission + capability gate for one control; tooltip with the reason when disabled.
struct Gate {
    bool        ok = true;
    std::string why;
};
Gate Check(uint32_t category, Rule rule, int target, bool available = true) {
    Gate g;
    if (!available) {
        g.ok = false;
        g.why = "Unavailable: the game functions for this feature were not found in this game build";
        return g;
    }
    g.ok = edits::Allowed(category, rule, target, &g.why);
    return g;
}
void Tip(const Gate& g) {
    if (!g.ok && !g.why.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", g.why.c_str());
}
void TipIf(bool show, const char* text) {
    if (show && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", text);
}

ImVec4 RelColor(int kind, float v) {
    if (kind == 2) {
        if (v >= 0.6f) return theme::Bad();
        if (v >= 0.3f) return theme::Warn();
        return theme::Text();
    }
    if (v >= 0.4f) return theme::Good();
    if (v <= -0.4f) return theme::Bad();
    return theme::Text();
}

// Country picker: kit combo with a search box and the active countries (sorted by name).
bool RegionPicker(const char* id, int* region, const char* noneLabel = nullptr) {
    std::string preview = (*region == 0 && noneLabel) ? std::string(noneLabel) : Name(*region);
    if (*region != 0 && *region == game::PlayerRegion()) preview += " (you)";
    const float wdt = ImGui::CalcItemWidth();
    ImGui::SetNextWindowSizeConstraints(ImVec2(std::max(wdt, w::Px(240)), 0.0f), ImVec2(FLT_MAX, FLT_MAX));
    bool changed = false;
    if (w::BeginCombo(id, preview.c_str(), ImGuiComboFlags_HeightLargest)) {
        if (ImGui::IsWindowAppearing()) {
            g_pickFilter[0] = '\0';
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(-FLT_MIN);
        w::SearchBox("##search", g_pickFilter, sizeof g_pickFilter, "Search countries");
        std::vector<const gp::RegionRow*> rows;
        for (const gp::RegionRow& r : gp::Regions())
            if (gp::ContainsNoCase(r.name, g_pickFilter)) rows.push_back(&r);
        const bool showNone = noneLabel && g_pickFilter[0] == '\0';
        if (ImGui::BeginChild("##list", ImVec2(0.0f, w::Px(280)), ImGuiChildFlags_None)) {
            if (showNone && w::ComboItem(noneLabel, *region == 0)) {
                *region = 0;
                changed = true;
                ImGui::CloseCurrentPopup();
            }
            ImGuiListClipper clip;
            clip.Begin(static_cast<int>(rows.size()));
            while (clip.Step()) {
                for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
                    const gp::RegionRow& r = *rows[static_cast<size_t>(i)];
                    ImGui::PushID(r.index);
                    std::string label = r.name;
                    if (r.index == game::PlayerRegion()) label += " (you)";
                    if (w::ComboItem(label.c_str(), *region == r.index) && *region != r.index) {
                        *region = r.index;
                        changed = true;
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::PopID();
                }
            }
            if (rows.empty() && !showNone) w::Muted("No country matches");
        }
        ImGui::EndChild();
        w::EndCombo();
    }
    return changed;
}

// Non-destructive action that asks first (accent confirm).
bool ConfirmButton(const char* label, const char* title, const char* body, w::ButtonKind kind = w::ButtonKind::Secondary,
                   ImVec2 size = ImVec2(0, 0)) {
    ImGui::PushID(label);
    if (w::Button(label, kind, size)) ImGui::OpenPopup("##confirm");
    bool confirmed = false;
    if (w::BeginDialog("##confirm", title)) {
        w::DialogText(body);
        if (w::DialogActions(kind == w::ButtonKind::Danger ? "Confirm" : "Apply", kind == w::ButtonKind::Danger ? w::ButtonKind::Danger
                                                                                                                 : w::ButtonKind::Primary) ==
            w::DialogResult::Confirm)
            confirmed = true;
        w::EndDialog();
    }
    ImGui::PopID();
    return confirmed;
}

void EnsurePair(PageState& ps) {
    const int player = game::PlayerRegion();
    if (!ps.init || !game::RegionActive(ps.a)) ps.a = game::RegionActive(player) ? player : FirstOther(0);
    if (!ps.init || !game::RegionActive(ps.b) || ps.b == ps.a) {
        const int sel = game::SelectedRegion();
        ps.b = (sel > 0 && sel != ps.a && game::RegionActive(sel)) ? sel : FirstOther(ps.a);
    }
    ps.init = true;
}

void Refresh(PageState& ps, bool force) {
    const double now = NowSeconds();
    if (!force && ps.at >= 0.0 && now - ps.at < 0.25) return;
    ps.at = now;
    for (int k = 0; k < 3; ++k) {
        ps.ab[k] = game::Relation(ps.a, ps.b, k);
        ps.ba[k] = game::Relation(ps.b, ps.a, k);
    }
    ps.warAB = game::AtWar(ps.a, ps.b);
    ps.warBA = game::AtWar(ps.b, ps.a);
    if (ps.draftA != ps.a || ps.draftB != ps.b) {
        ps.draftA = ps.a;
        ps.draftB = ps.b;
        for (bool& d : ps.dirty) d = false;
    }
    for (int k = 0; k < 3; ++k)
        if (!ps.dirty[k]) ps.draft[k] = ps.ab[k];
    edits::StandingInfo si;
    if (ps.standingFor != ps.a) {
        ps.standingFor = ps.a;
        for (bool& d : ps.standingDirty) d = false;
    }
    if (edits::ReadStanding(ps.a, si)) {
        const float v[3] = {si.treatyIntegrity, si.treatyIntegrityMod, si.worldIntegrity};
        for (int k = 0; k < 3; ++k)
            if (!ps.standingDirty[k]) ps.standing[k] = v[k];
    }
}

bool AtWar(const PageState& ps) { return ps.warAB || ps.warBA; }
std::string PairText(const PageState& ps) { return Name(ps.a) + " and " + Name(ps.b); }

// ---------------------------------------------------------------- Countries (pair picker)
void DrawPair(PageState& ps) {
    w::BeginCard("##pair");
    w::BeginCardHeader("Countries", "every action on this page is between these two");
    w::CardHeaderRight();
    if (w::SecondaryButton("Swap")) {
        std::swap(ps.a, ps.b);
        Refresh(ps, true);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Swap country A and country B");
    w::EndCardHeader();

    w::BeginForm("##abform");
    w::FormRow("Country A", "The acting side: A signs, declares war, sanctions and is edited in World standing.");
    if (RegionPicker("##a", &ps.a)) {
        if (ps.b == ps.a) ps.b = FirstOther(ps.a);
        Refresh(ps, true);
    }
    w::FormRow("Country B", "The other side of every action.");
    if (RegionPicker("##b", &ps.b)) {
        if (ps.b == ps.a) ps.a = FirstOther(ps.b);
        Refresh(ps, true);
    }
    // Status badges: they wrap inside the value column on narrow windows.
    struct Chip { const char* text; ImVec4 color; };
    std::vector<Chip> chips;
    chips.push_back(AtWar(ps) ? Chip{"At war", theme::Bad()} : Chip{"At peace", theme::Good()});
    if (edits::TreatyActive(ps.a, ps.b, 3) || edits::TreatyActive(ps.b, ps.a, 3)) chips.push_back({"Ceasefire", theme::Warn()});
    const int ma = game::RegionMaster(ps.a), mb = game::RegionMaster(ps.b);
    if (mb == ps.a) chips.push_back({"B is a puppet of A", theme::Info()});
    else if (ma == ps.b) chips.push_back({"A is a puppet of B", theme::Info()});
    else if (ma != 0 && ma == mb) chips.push_back({"Same master", theme::Info()});
    if (edits::Sanctioned(ps.a, ps.b)) chips.push_back({"A sanctions B", theme::Warn()});
    {
        const mods::ModState ms = mods::Snapshot();
        const uint16_t ca = game::RegionCvpId(ps.a), cb = game::RegionCvpId(ps.b);
        if (ca && cb && (mods::WarProtected(ms, ca, cb) || mods::WarProtected(ms, cb, ca))) chips.push_back({"War protected", theme::Info()});
    }
    if (ps.a == game::PlayerRegion() || ps.b == game::PlayerRegion()) chips.push_back({"Involves you", theme::Accent()});
    w::FormRow("Status");
    const float x0 = ImGui::GetCursorPosX();
    const float right = x0 + ImGui::CalcItemWidth();
    ImGui::AlignTextToFramePadding();
    for (size_t i = 0; i < chips.size(); ++i) {
        ImGui::PushFont(theme::F().small);
        const float cw = ImGui::CalcTextSize(chips[i].text).x + w::Px(16);
        ImGui::PopFont();
        if (i > 0) {
            w::SameRow();
            if (ImGui::GetCursorPosX() + cw > right) {   // next line, same column
                ImGui::NewLine();
                ImGui::SetCursorPosX(x0);
                ImGui::AlignTextToFramePadding();
            }
        }
        w::Badge(chips[i].text, chips[i].color);
    }
    w::EndForm();
    w::EndCard();
}

// ---------------------------------------------------------------- Relations
void ApplyRelation(PageState& ps, int kind, float value) {
    std::string why;
    const bool ok = edits::SetRelation(ps.a, ps.b, kind, value, ps.symmetric, &why);
    std::string what = std::string(kKinds[kind].label) + " relation of " + Name(ps.a) + (ps.symmetric ? " and " : " towards ") + Name(ps.b) +
                       " set to " + w::Signed(value, 2);
    if (kind == 2) what = "War justification of " + Name(ps.a) + (ps.symmetric ? " and " : " against ") + Name(ps.b) + " set to " + w::Fixed(value, 2);
    gp::ReportEdit(ok, why, what);
    if (ok) ps.dirty[kind] = false;
}

void ApplyPreset(PageState& ps, bool love) {
    std::string why, lastWhy;
    int failed = 0;
    for (int k = 0; k < 3; ++k) {
        if (!edits::SetRelation(ps.a, ps.b, k, love ? kKinds[k].love : kKinds[k].hate, ps.symmetric, &why)) {
            ++failed;
            lastWhy = why;
        }
        ps.dirty[k] = false;
    }
    std::string what = PairText(ps) + (love ? " are now friends" : " are now enemies");
    if (!ps.symmetric) what = Name(ps.a) + (love ? " now likes " : " now dislikes ") + Name(ps.b);
    gp::ReportEdit(failed == 0, lastWhy, what);
}

// Relation locks of the pair A -> B (by kind), from the replicated state.
struct PairLocks {
    bool  any = false;
    bool  locked[3] = {};
    float value[3] = {};
};
PairLocks LocksOf(const mods::ModState& s, int a, int b) {
    PairLocks out;
    const uint16_t ca = game::RegionCvpId(a), cb = game::RegionCvpId(b);
    for (const mods::RelationLock& l : s.relationLocks) {
        if (l.a != ca || l.b != cb || l.kind > 2) continue;
        out.any = true;
        out.locked[l.kind] = true;
        out.value[l.kind] = l.value;
    }
    return out;
}

void DrawRelations(PageState& ps) {
    w::BeginCard("##relations");
    w::BeginCardHeader("Relations", nullptr);
    w::CardHeaderRight();
    w::Toggle("Both directions", &ps.symmetric);
    w::SameRow();
    w::Help("On: a new value is written for A towards B and for B towards A. Off: only how A regards B changes.");
    w::EndCardHeader();

    const Gate g = Check(edits::kCatDiplomacy, Rule::Own, ps.a);
    const mods::ModState ms = mods::Snapshot();
    const PairLocks locks = LocksOf(ms, ps.a, ps.b);
    float labelW = 0.0f;
    for (const KindDef& k : kKinds) labelW = std::max(labelW, ImGui::CalcTextSize(k.label).x);
    const float valueColW = w::Px(76);
    if (w::BeginTable("##rel", 5)) {
        w::TableColumn("Relation", std::ceil(labelW) + w::Px(4));
        w::TableColumn("A to B", valueColW, w::Align::Right);
        w::TableColumn("B to A", valueColW, w::Align::Right);
        w::TableColumn("New value");
        w::TableColumn("##apply", w::ButtonW("Apply"));
        w::TableHeaders();
        for (int k = 0; k < 3; ++k) {
            const KindDef& kd = kKinds[k];
            ImGui::PushID(k);
            w::TableRow();
            ImGui::TableNextColumn();
            w::CellText(kd.label, locks.locked[k] ? theme::Accent() : ImVec4(0, 0, 0, 0));
            if (locks.locked[k] && ImGui::IsItemHovered())
                ImGui::SetTooltip("Locked at %s by the host: the value is restored every game day", w::Signed(locks.value[k], 2).c_str());
            const bool wj = k == 2;
            ImGui::TableNextColumn();
            w::CellMono((wj ? w::Fixed(ps.ab[k], 2) : w::Signed(ps.ab[k], 2)).c_str(), RelColor(k, ps.ab[k]));
            ImGui::TableNextColumn();
            w::CellMono((wj ? w::Fixed(ps.ba[k], 2) : w::Signed(ps.ba[k], 2)).c_str(), RelColor(k, ps.ba[k]));
            ImGui::TableNextColumn();
            // Never hide an out-of-range live value: widen the range to include it.
            const float lo = std::min(kd.min, std::floor(ps.draft[k])), hi = std::max(kd.max, std::ceil(ps.draft[k]));
            ImGui::BeginDisabled(!g.ok);
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (w::Slider("##v", &ps.draft[k], lo, hi, 2, !wj)) ps.dirty[k] = true;
            ImGui::EndDisabled();
            Tip(g);
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(!g.ok || !ps.dirty[k]);
            if (w::Button("Apply", ps.dirty[k] ? w::ButtonKind::Primary : w::ButtonKind::Secondary, ImVec2(-FLT_MIN, 0)))
                ApplyRelation(ps, k, ps.draft[k]);
            ImGui::EndDisabled();
            Tip(g);
            ImGui::PopID();
        }
        w::EndTable();
    }

    w::VSpace(w::GapSm());
    ImGui::BeginDisabled(!g.ok);
    w::BeginButtonRow(2);
    if (w::RowButton("Make friends")) ApplyPreset(ps, true);
    TipIf(g.ok, "Diplomatic +1, civilian +1, war justification 0");
    Tip(g);
    if (w::RowButton("Make enemies")) ApplyPreset(ps, false);
    TipIf(g.ok, "Diplomatic -1, civilian -1, war justification 1");
    Tip(g);
    w::EndButtonRow();
    ImGui::EndDisabled();

    // Relation locks (host): keep the values above, restored every game day.
    const Gate gl = Check(edits::kCatDiplomacy, Rule::Host, ps.a);
    ImGui::SameLine();
    w::BeginRightGroup("##lockgrp");
    ImGui::BeginDisabled(!gl.ok);
    if (locks.any) {
        if (w::SecondaryButton("Unlock")) {
            std::string why, lastWhy;
            int failed = 0;
            for (int k = 0; k < 3; ++k)
                if (locks.locked[k] && !edits::SetRelationLock(ps.a, ps.b, k, locks.value[k], false, ps.symmetric, &why)) {
                    ++failed;
                    lastWhy = why;
                }
            gp::ReportEdit(failed == 0, lastWhy, "Relations of " + PairText(ps) + " unlocked");
        }
        TipIf(gl.ok, "Remove the relation locks of this pair");
    } else {
        if (w::SecondaryButton("Lock values")) {
            std::string why, lastWhy;
            int failed = 0;
            for (int k = 0; k < 3; ++k)
                if (!edits::SetRelationLock(ps.a, ps.b, k, ps.draft[k], true, ps.symmetric, &why)) {
                    ++failed;
                    lastWhy = why;
                }
            for (bool& d : ps.dirty) d = false;
            gp::ReportEdit(failed == 0, lastWhy, "Relations of " + PairText(ps) + " locked");
        }
        TipIf(gl.ok, "Write the new values and restore them every game day (host only)");
    }
    ImGui::EndDisabled();
    Tip(gl);
    w::EndRightGroup();
    w::VSpace(w::GapSm());
    w::Caption(kKindsHelp);
    w::EndCard();
}

// ---------------------------------------------------------------- Treaties
uint8_t TreatyFlags(const PageState& ps) {
    uint8_t f = 0;
    if (ps.treatyPackaged) f |= edits::kTreatyIncludePackaged;
    if (ps.treatyEffects) f |= edits::kTreatyApplyEffects;
    if (ps.treatySilent) f |= edits::kTreatySilent;
    if (!ps.treatyMutual) f |= edits::kTreatyOneWay;
    return f;
}

const char* TreatyStatus(bool ab, bool ba) {
    if (ab && ba) return "Both";
    if (ab) return "A only";
    if (ba) return "B only";
    return "-";
}

void DrawTreaties(PageState& ps) {
    w::BeginCard("##treaties");
    w::BeginCardHeader("Treaties", nullptr);
    w::CardHeaderRight();
    ImGui::SetNextItemWidth(std::min(w::Px(220), std::max(w::Px(140), ImGui::GetContentRegionAvail().x * 0.4f)));
    w::SearchBox("##tsearch", ps.treatyFilter, sizeof ps.treatyFilter, "Search treaties");
    w::EndCardHeader();

    const bool canForce = SigEither("treaty", "treaty_fn") && sigs::Ok("rtreaties_table");
    const Gate g = Check(edits::kCatDiplomacy, Rule::Own, ps.a, canForce);

    if (w::BeginColumns("##topts", 2, w::GapSm())) {
        w::NextColumn();
        w::Toggle("Both sides", &ps.treatyMutual);
        w::SameRow();
        w::Help("On: the treaty is changed for A and for B. Off: only A's side changes (one way).");
        w::NextColumn();
        w::Toggle("Silent", &ps.treatySilent);
        w::SameRow();
        w::Help("On: no news messages are posted.");
        w::NextColumn();
        w::Toggle("Include packaged treaties", &ps.treatyPackaged);
        w::SameRow();
        w::Help("Also sign the treaties that come with this one, as the game does. This cascades: an alliance pulls in "
                "related treaties, and research cooperation pulls in tech sharing.");
        w::NextColumn();
        w::Toggle("Apply world reaction", &ps.treatyEffects);
        w::SameRow();
        w::Help("Apply the game's usual effects of the treaty change. This shifts relations with other countries around "
                "the world.");
        w::EndColumns();
    }
    w::VSpace(w::GapSm());

    const std::vector<edits::TreatyInfo>& all = edits::Treaties();
    std::vector<const edits::TreatyInfo*> rows;
    for (const edits::TreatyInfo& t : all)
        if (gp::ContainsNoCase(t.name, ps.treatyFilter)) rows.push_back(&t);
    if (all.empty()) {
        w::Caption("The treaty list is not available in this game build.");
    } else if (rows.empty()) {
        w::Caption("No treaty matches the search.");
    } else {
        constexpr int kVisibleRows = 8;
        const float rowH = w::ControlH() + w::Px(8);
        const float height = static_cast<int>(rows.size()) > kVisibleRows ? w::ControlH() + rowH * kVisibleRows : 0.0f;
        const float actionW = std::max(w::ButtonW("Sign"), w::ButtonW("End"));
        if (w::BeginTable("##tlist", 3, 0, height)) {
            w::TableColumn("Treaty");
            w::TableColumn("In force", w::Px(88));
            w::TableColumn("##action", actionW);
            w::TableHeaders();
            for (const edits::TreatyInfo* t : rows) {
                ImGui::PushID(t->id);
                w::TableRow();
                const bool ab = edits::TreatyActive(ps.a, ps.b, t->id), ba = edits::TreatyActive(ps.b, ps.a, t->id);
                ImGui::TableNextColumn();
                w::CellText(t->name.c_str());
                ImGui::TableNextColumn();
                w::CellText(TreatyStatus(ab, ba), (ab || ba) ? theme::Good() : theme::TextMuted());
                ImGui::TableNextColumn();
                const bool active = ab || ba;
                ImGui::BeginDisabled(!g.ok);
                if (w::Button(active ? "End" : "Sign", w::ButtonKind::Secondary, ImVec2(-FLT_MIN, 0))) {
                    std::string why;
                    const bool ok = edits::SetTreaty(ps.a, ps.b, t->id, !active, TreatyFlags(ps), &why);
                    gp::ReportEdit(ok, why, (active ? "Ended " : "Signed ") + t->name + " between " + PairText(ps));
                }
                ImGui::EndDisabled();
                Tip(g);
                ImGui::PopID();
            }
            w::EndTable();
        }
    }

    // Native cancellation (penalties, pending offers) as the diplomacy screen does it.
    w::VSpace(w::Gap());
    w::Divider();
    w::VSpace(w::Gap());
    const bool canCancel = SigEither("cancel_treaty", "cancel_treaty_fn") && SigEither("cancel_all_treaties", "cancel_all_treaties_fn");
    const Gate gc = Check(edits::kCatDiplomacy, Rule::Own, ps.a, canCancel);
    std::vector<const char*> names;
    names.push_back("Every treaty");
    for (const edits::TreatyInfo& t : all) names.push_back(t.name.c_str());
    ps.cancelPick = std::clamp(ps.cancelPick, 0, static_cast<int>(names.size()) - 1);
    w::BeginForm("##cancel", w::ButtonW("Cancel treaty"));
    w::FormRow("Cancel treaty", "Cancels the way the game does it: the usual penalties apply unless No penalty is on. "
                                "Both sides follows the toggle above.");
    ImGui::BeginDisabled(!gc.ok);
    w::Combo("##cpick", &ps.cancelPick, names.data(), static_cast<int>(names.size()));
    ImGui::EndDisabled();
    Tip(gc);
    w::FormAction();
    ImGui::BeginDisabled(!gc.ok);
    const std::string what = ps.cancelPick == 0 ? std::string("every treaty") : std::string(names[static_cast<size_t>(ps.cancelPick)]);
    const std::string body = "Cancel " + what + " between " + PairText(ps) + "? " +
                             (ps.cancelNoPenalty ? "No penalty applies." : "The game's usual penalties apply.");
    if (w::DangerButton("Cancel treaty", body.c_str())) {
        const int id = ps.cancelPick == 0 ? edits::kAllTreaties : all[static_cast<size_t>(ps.cancelPick - 1)].id;
        std::string why;
        const bool ok = edits::CancelTreaty(ps.a, ps.b, id, ps.cancelNoPenalty, ps.treatyMutual, ps.cancelClear, &why);
        gp::ReportEdit(ok, why, "Cancelled " + what + " between " + PairText(ps));
    }
    ImGui::EndDisabled();
    Tip(gc);
    w::FormRow("Options");
    w::Toggle("No penalty", &ps.cancelNoPenalty);
    w::SameRow();
    w::Toggle("Clear pending offers", &ps.cancelClear);
    w::EndForm();
    w::EndCard();
}

// ---------------------------------------------------------------- War and peace
void DrawWarPeace(PageState& ps) {
    w::BeginCard("##war");
    w::BeginCardHeader("War and peace", nullptr);
    w::CardHeaderRight();
    if (AtWar(ps)) w::Badge("At war", theme::Bad());
    else w::Badge("At peace", theme::Good());
    w::EndCardHeader();

    const bool war = AtWar(ps);
    const float actionW = std::max({w::ButtonW("Declare war"), w::ButtonW("Make peace"), w::ButtonW("Adjust")});
    w::BeginForm("##warform", actionW);

    // Declare war (D2)
    Gate gw = Check(edits::kCatDiplomacy, Rule::Own, ps.a, SigEither("declare_war", "declare_war_fn"));
    if (gw.ok && war) {
        gw.ok = false;
        gw.why = "These countries are already at war";
    }
    w::FormRow("Declare war", "A declares war on B; both sides are at war at once. The game refuses a war on a master, a "
                              "puppet or a fellow puppet, and war protection blocks it.");
    w::Toggle("No penalty##war", &ps.warNoPenalty);
    w::SameRow();
    w::Help("Skip the world standing and relation penalties of declaring war.");
    w::FormAction();
    ImGui::BeginDisabled(!gw.ok);
    {
        const std::string body = Name(ps.a) + " declares war on " + Name(ps.b) + "." +
                                 (ps.warNoPenalty ? " No penalty applies." : " The usual penalties apply.");
        if (w::DangerButton("Declare war", body.c_str())) {
            std::string why;
            const bool ok = edits::DeclareWar(ps.a, ps.b, ps.warNoPenalty, &why);
            gp::ReportEdit(ok, why, Name(ps.a) + " declared war on " + Name(ps.b));
        }
    }
    ImGui::EndDisabled();
    Tip(gw);

    // Peace (D3)
    const bool canPeace = SigEither("end_hostilities", "end_hostilities_fn") &&
                          (ps.peaceKind == edits::kPeaceEndWar || SigEither("treaty", "treaty_fn"));
    Gate gp2 = Check(edits::kCatDiplomacy, Rule::Own, ps.a, canPeace);
    if (gp2.ok && !war) {
        gp2.ok = false;
        gp2.why = "These countries are not at war";
    }
    w::FormRow("Make peace", "Peace treaty: signs peace and ends the war. Ceasefire: stops the fighting without peace. End the "
                             "war only: clears the war without a treaty. With the game's border options on, peace can move "
                             "border hexes.");
    ImGui::BeginDisabled(!gp2.ok);
    w::Combo("##peacekind", &ps.peaceKind, kPeaceKinds, 3);
    ImGui::EndDisabled();
    Tip(gp2);
    w::FormAction();
    ImGui::BeginDisabled(!gp2.ok);
    if (w::PrimaryButton("Make peace", ImVec2(w::FormActionW(), 0))) {
        std::string why;
        const bool ok = edits::MakePeace(ps.a, ps.b, ps.peaceKind, &why);
        gp::ReportEdit(ok, why, std::string(kPeaceKinds[ps.peaceKind]) + " between " + PairText(ps));
    }
    ImGui::EndDisabled();
    Tip(gp2);

    // Sanctions (D6)
    const Gate gs = Check(edits::kCatDiplomacy, Rule::Own, ps.a, sigs::Ok("set_sanction"));
    w::FormRow("Sanctions", "Trade sanctions of A against B. The change takes effect at once.");
    bool sanctioned = edits::Sanctioned(ps.a, ps.b);
    ImGui::BeginDisabled(!gs.ok);
    if (w::Toggle("A sanctions B", &sanctioned)) {
        std::string why;
        const bool ok = edits::SetSanction(ps.a, ps.b, sanctioned, &why);
        gp::ReportEdit(ok, why, Name(ps.a) + (sanctioned ? " imposed sanctions on " : " lifted sanctions on ") + Name(ps.b));
    }
    ImGui::EndDisabled();
    Tip(gs);

    // War justification change (D9)
    const Gate gj = Check(edits::kCatDiplomacy, Rule::Own, ps.a, SigEither("adjust_war_justification", "adjust_war_justification_fn"));
    w::FormRow("War justification", "Changes A's war justification against B the way the game does (-10 to 10). It also "
                                     "lowers diplomatic relations by a quarter of the change and civilian relations by 0.15 "
                                     "times the change. Small increases stop at 1.5.");
    ImGui::BeginDisabled(!gj.ok);
    w::InputNumber("##wjdelta", &ps.wjDelta, 2, -10.0, 10.0);
    ImGui::EndDisabled();
    Tip(gj);
    w::FormAction();
    ImGui::BeginDisabled(!gj.ok || w::NormZero(ps.wjDelta, 2) == 0.0);
    if (w::SecondaryButton("Adjust", ImVec2(w::FormActionW(), 0))) {
        std::string why;
        const bool ok = edits::AdjustWarJustification(ps.a, ps.b, static_cast<float>(ps.wjDelta), &why);
        gp::ReportEdit(ok, why, "War justification of " + Name(ps.a) + " against " + Name(ps.b) + " changed by " + w::Signed(ps.wjDelta, 2));
    }
    ImGui::EndDisabled();
    Tip(gj);
    w::EndForm();
    w::EndCard();
}

// ---------------------------------------------------------------- World standing (country A)
void DrawStanding(PageState& ps) {
    w::BeginCard("##standing");
    w::CardHeader("World standing", "of country A");
    edits::StandingInfo si;
    const bool have = edits::ReadStanding(ps.a, si);
    const bool canStanding = sigs::Ok("off_treaty_integrity") && sigs::Ok("off_treaty_integrity_mod") && sigs::Ok("off_world_integrity");
    const Gate g = Check(edits::kCatDiplomacy, Rule::Own, ps.a, canStanding && have);

    struct Row { const char* label; const char* help; float min, max; bool sign; };
    static constexpr Row kRows[3] = {
        {"Treaty integrity", "How reliably the country keeps its treaties, 0 to 1. Drifts back over time.", 0.0f, 1.0f, false},
        {"Integrity modifier", "Temporary change to treaty integrity, -1 to 1. Fades over time.", -1.0f, 1.0f, true},
        {"World integrity", "The country's standing with the world, 0 to 1. Drifts back over time.", 0.0f, 1.0f, false},
    };
    w::BeginForm("##standform", w::ButtonW("Apply"));
    w::FormText("Country", Name(ps.a).c_str());
    for (int k = 0; k < 3; ++k) {
        ImGui::PushID(k);
        w::FormRow(kRows[k].label, kRows[k].help);
        ImGui::BeginDisabled(!g.ok);
        if (w::Slider("##s", &ps.standing[k], kRows[k].min, kRows[k].max, 2, kRows[k].sign)) ps.standingDirty[k] = true;
        ImGui::EndDisabled();
        Tip(g);
        w::FormAction();
        ImGui::BeginDisabled(!g.ok || !ps.standingDirty[k]);
        if (w::Button("Apply", ps.standingDirty[k] ? w::ButtonKind::Primary : w::ButtonKind::Secondary, ImVec2(w::FormActionW(), 0))) {
            std::string why;
            const bool ok = edits::SetIntegrity(ps.a, k, ps.standing[k], &why);
            const std::string v = kRows[k].sign ? w::Signed(ps.standing[k], 2) : w::Fixed(ps.standing[k], 2);
            gp::ReportEdit(ok, why, std::string(kRows[k].label) + " of " + Name(ps.a) + " set to " + v);
            if (ok) ps.standingDirty[k] = false;
        }
        ImGui::EndDisabled();
        Tip(g);
        ImGui::PopID();
    }

    // World Market membership (D7)
    const Gate gm = Check(edits::kCatDiplomacy, Rule::Own, ps.a, SigEither("set_wm_membership", "set_wm_membership_fn") && sigs::Ok("off_wm_member"));
    w::FormRow("World Market", "Membership of the World Market. Joining costs treasury, as it does in the game.");
    bool member = edits::IsWorldMarketMember(ps.a);
    ImGui::BeginDisabled(!gm.ok);
    if (w::Toggle("Member", &member)) {
        std::string why;
        const bool ok = edits::SetWorldMarketMember(ps.a, member, &why);
        gp::ReportEdit(ok, why, Name(ps.a) + (member ? " joined the World Market" : " left the World Market"));
    }
    ImGui::EndDisabled();
    Tip(gm);
    w::EndForm();
    w::EndCard();
}

// ---------------------------------------------------------------- Protections (host)
void DrawProtections(PageState& ps) {
    w::BeginCard("##protect");
    w::CardHeader("Protections", "kept on every game day; host only in multiplayer");
    const mods::ModState ms = mods::Snapshot();
    const uint16_t ca = game::RegionCvpId(ps.a), cb = game::RegionCvpId(ps.b);
    const Gate g = Check(edits::kCatDiplomacy, Rule::Host, ps.a);

    auto flagged = [&](uint16_t cvp) {
        const mods::RegionMods* m = mods::FindRegion(ms, cvp);
        return m && (m->flags & mods::kModWarProtected);
    };
    bool pairOn = false;
    for (const mods::WarProtectPair& p : ms.warProtectPairs)
        if (p.a == std::min(ca, cb) && p.b == std::max(ca, cb)) pairOn = true;

    w::BeginForm("##protform");
    struct Opt { int region; int other; bool on; const char* label; const char* toggle; };
    const Opt opts[3] = {
        {ps.a, 0, flagged(ca), "Country A", "No war with this country##pa"},
        {ps.b, 0, flagged(cb), "Country B", "No war with this country##pb"},
        {ps.a, ps.b, pairOn, "Between A and B", "Keep them at peace##pp"},
    };
    for (const Opt& o : opts) {
        w::FormRow(o.label, o.other ? "No war between A and B: declarations are blocked and any war is ended within a day."
                                    : "No country may be at war with this one: declarations are blocked and any war is ended "
                                      "within a day.");
        bool v = o.on;
        ImGui::BeginDisabled(!g.ok);
        if (w::Toggle(o.toggle, &v)) {
            std::string why;
            const bool ok = edits::SetWarProtection(o.region, o.other, v, &why);
            const std::string who = o.other ? PairText(ps) : Name(o.region);
            gp::ReportEdit(ok, why, std::string(v ? "War protection on for " : "War protection off for ") + who);
        }
        ImGui::EndDisabled();
        Tip(g);
    }
    w::EndForm();

    // Everything protected or locked, in any pair.
    w::VSpace(w::Gap());
    struct Entry { int kind; uint16_t a, b; uint8_t rel; float value; };   // kind 0 country, 1 pair, 2 relation lock
    std::vector<Entry> entries;
    for (const auto& [cvp, m] : ms.regions)
        if (m.flags & mods::kModWarProtected) entries.push_back({0, cvp, 0, 0, 0.0f});
    for (const mods::WarProtectPair& p : ms.warProtectPairs) entries.push_back({1, p.a, p.b, 0, 0.0f});
    for (const mods::RelationLock& l : ms.relationLocks) entries.push_back({2, l.a, l.b, l.kind, l.value});
    auto label = [](uint16_t cvp) {
        const int idx = game::RegionIndexFromCvp(cvp);
        return idx > 0 ? Name(idx) : "Country " + std::to_string(cvp);
    };
    if (entries.empty()) {
        w::Caption("No country is protected and no relation is locked.");
    } else {
        auto kindText = [](const Entry& e) {
            return e.kind == 0 ? std::string("No war") : e.kind == 1 ? std::string("Peace") : std::string(kKinds[e.rel].label);
        };
        float kindW = ImGui::CalcTextSize("Protection").x;
        for (const Entry& e : entries) kindW = std::max(kindW, ImGui::CalcTextSize(kindText(e).c_str()).x);
        if (w::BeginTable("##plist", 4)) {
            w::TableColumn("Protection", std::ceil(kindW) + w::Px(4));
            w::TableColumn("Countries");
            w::TableColumn("Value", w::Px(64), w::Align::Right);
            w::TableColumn("##remove", w::ButtonW("Remove"));
            w::TableHeaders();
            int row = 0;
            for (const Entry& e : entries) {
                ImGui::PushID(row++);
                w::TableRow();
                ImGui::TableNextColumn();
                const std::string kind = kindText(e);
                w::CellText(kind.c_str());
                ImGui::TableNextColumn();
                const std::string who = e.kind == 0 ? label(e.a) : label(e.a) + (e.kind == 1 ? " and " : " to ") + label(e.b);
                w::CellText(who.c_str());
                ImGui::TableNextColumn();
                w::CellMono(e.kind == 2 ? w::Signed(e.value, 2).c_str() : "-", e.kind == 2 ? ImVec4(0, 0, 0, 0) : theme::TextMuted());
                ImGui::TableNextColumn();
                ImGui::BeginDisabled(!g.ok);
                if (w::SecondaryButton("Remove", ImVec2(-FLT_MIN, 0))) {
                    std::string why;
                    const int ia = game::RegionIndexFromCvp(e.a), ib = e.b ? game::RegionIndexFromCvp(e.b) : 0;
                    bool ok = false;
                    if (e.kind == 2) ok = edits::SetRelationLock(ia, ib, e.rel, e.value, false, false, &why);
                    else ok = edits::SetWarProtection(ia, e.kind == 1 ? ib : 0, false, &why);
                    gp::ReportEdit(ok, why, std::string(e.kind == 2 ? "Removed the relation lock: " : "Removed war protection: ") + who);
                }
                ImGui::EndDisabled();
                Tip(g);
                ImGui::PopID();
            }
            w::EndTable();
        }
    }
    w::EndCard();
}

// ---------------------------------------------------------------- Global (host)
void DrawGlobal(PageState& ps) {
    w::BeginCard("##global");
    w::CardHeader("Global war and peace", "every country; host only in multiplayer");
    const mods::ModState ms = mods::Snapshot();
    const int maxIdx = std::max(1, game::RegionMaxIndex());
    const float actionW = std::max({w::ButtonW("Start"), w::ButtonW("Stop")});

    // World peace (D4)
    const Gate gp2 = Check(edits::kCatDiplomacy, Rule::Host, 0, SigEither("treaty", "treaty_fn") && SigEither("end_hostilities", "end_hostilities_fn"));
    w::BeginForm("##globalform", actionW);
    w::FormRow("World peace", "Ends every war in the world, a few hundred country pairs per game minute while the game runs. "
                              "Wars of the excepted country continue.");
    const mods::WorldPeaceCursor& wp = ms.global.worldPeace;
    if (wp.active) {
        const float frac = static_cast<float>(wp.i) / static_cast<float>(maxIdx);
        const std::string t = "Country " + std::to_string(wp.i) + " of " + std::to_string(maxIdx);
        ImGui::SetNextItemWidth(ImGui::CalcItemWidth());
        w::ProgressBar(frac, t.c_str(), theme::Good());
        w::FormAction();
        ImGui::BeginDisabled(!gp2.ok);
        if (w::SecondaryButton("Stop##peace", ImVec2(w::FormActionW(), 0))) {
            std::string why;
            gp::ReportEdit(edits::WorldPeace(-1, &why), why, "World peace stopped");
        }
        ImGui::EndDisabled();
        Tip(gp2);
    } else {
        ImGui::BeginDisabled(!gp2.ok);
        RegionPicker("##except", &ps.peaceExcept, "No exception");
        ImGui::EndDisabled();
        Tip(gp2);
        w::FormAction();
        ImGui::BeginDisabled(!gp2.ok);
        const std::string body = ps.peaceExcept ? "End every war in the world except those of " + Name(ps.peaceExcept) + "?"
                                                : std::string("End every war in the world?");
        if (ConfirmButton("Start##peace", "World peace", body.c_str(), w::ButtonKind::Secondary, ImVec2(w::FormActionW(), 0))) {
            std::string why;
            gp::ReportEdit(edits::WorldPeace(ps.peaceExcept, &why), why, "World peace started");
        }
        ImGui::EndDisabled();
        Tip(gp2);
    }

    // Mass war (D12)
    const Gate gm = Check(edits::kCatDiplomacy, Rule::Host, 0, SigEither("declare_war", "declare_war_fn"));
    const mods::MassWarCursor& mw = ms.global.massWar;
    w::FormRow("Mass war", "Many war declarations without penalty, 64 per game minute while the game runs. War protection "
                           "is respected.");
    if (mw.active) {
        const float frac = static_cast<float>(mw.i) / static_cast<float>(maxIdx);
        const int ti = game::RegionIndexFromCvp(mw.targetCvp);
        const std::string t = (ti > 0 ? Name(ti) : std::string("Target")) + ", country " + std::to_string(mw.i) + " of " + std::to_string(maxIdx);
        ImGui::SetNextItemWidth(ImGui::CalcItemWidth());
        w::ProgressBar(frac, t.c_str(), theme::Bad());
        w::FormAction();
        ImGui::BeginDisabled(!gm.ok);
        if (w::SecondaryButton("Stop##war", ImVec2(w::FormActionW(), 0))) {
            std::string why;
            gp::ReportEdit(edits::MassWar(0, 0, &why), why, "Mass war stopped");
        }
        ImGui::EndDisabled();
        Tip(gm);
    } else {
        if (ps.massTarget == 0 || !game::RegionActive(ps.massTarget)) ps.massTarget = ps.b;
        ImGui::BeginDisabled(!gm.ok);
        RegionPicker("##masstarget", &ps.massTarget);
        ImGui::EndDisabled();
        Tip(gm);
        w::FormAction();
        ImGui::BeginDisabled(!gm.ok);
        const std::string body = ps.massMode == edits::kMassWarByTarget ? Name(ps.massTarget) + " declares war on every country."
                                                                        : "Every country declares war on " + Name(ps.massTarget) + ".";
        if (w::DangerButton("Start##war", body.c_str())) {
            std::string why;
            gp::ReportEdit(edits::MassWar(ps.massTarget, ps.massMode, &why), why, "Mass war started against " + Name(ps.massTarget));
        }
        ImGui::EndDisabled();
        Tip(gm);
        w::FormRow("Direction");
        ImGui::BeginDisabled(!gm.ok);
        w::Combo("##massmode", &ps.massMode, kMassWarModes, 2);
        ImGui::EndDisabled();
        Tip(gm);
    }

    // AI accepts every offer (D13): cheat_dip_flags bit 0x400.
    constexpr uint32_t kAcceptBit = 0x400;
    const Gate ga = Check(edits::kCatCheats, Rule::Host, 0, edits::CheatWordAvailable(edits::kWordCheatDipFlags));
    w::FormRow("AI accepts offers", "Computer-run countries accept every diplomatic offer. Applies to every player.");
    bool accept = (edits::CheatWordLive(edits::kWordCheatDipFlags) & kAcceptBit) != 0;
    ImGui::BeginDisabled(!ga.ok);
    if (w::Toggle("Accept every offer", &accept)) {
        std::string why;
        const bool ok = edits::SetCheatBits(edits::kWordCheatDipFlags, kAcceptBit, accept ? kAcceptBit : 0u, &why);
        gp::ReportEdit(ok, why, accept ? "The AI now accepts every offer" : "The AI decides on offers again");
    }
    ImGui::EndDisabled();
    Tip(ga);
    w::EndForm();
    w::EndCard();
}

// ---------------------------------------------------------------- World opinion (bulk)
void StartBulk(PageState& ps, bool love) {
    BulkJob& j = ps.job;
    j = BulkJob{};
    j.active = true;
    j.love = love;
    j.target = game::PlayerRegion();
    for (const gp::RegionRow& r : gp::Regions())
        if (r.index != j.target) j.regions.push_back(r.index);
}

// A few edits per frame keep the frame time flat. The sync engine holds at most 256 pending edits, and a
// full run is about 3 x 200 edits, so a refusal after earlier successes is back-pressure: wait and retry the
// same edit. A refusal before anything was queued means the feature is unavailable: stop at once.
void StepBulk(PageState& ps) {
    BulkJob& j = ps.job;
    if (!j.active) return;
    constexpr int    kEditsPerFrame = 6;
    constexpr int    kMaxRetries = 40;       // x kRetryDelay = give up on one edit after about 10 s
    constexpr double kRetryDelay = 0.25;
    const double now = NowSeconds();
    if (now < j.retryAt) return;
    if (!game::RegionActive(j.target)) {
        j.lastWhy = "your country is no longer active";
        j.failed += static_cast<int>(j.regions.size() - j.pos);
        j.pos = j.regions.size();
    }
    std::string why;
    for (int n = 0; n < kEditsPerFrame && j.pos < j.regions.size(); ++n) {
        const int other = j.regions[j.pos];
        if (!game::RegionActive(other)) {
            ++j.pos;
            j.kind = 0;
            continue;
        }
        const int k = j.kind;
        if (edits::SetRelation(j.target, other, k, j.love ? kKinds[k].love : kKinds[k].hate, true, &why)) {
            j.retries = 0;
            if (++j.kind == 3) {
                ++j.queued;
                ++j.pos;
                j.kind = 0;
            }
            continue;
        }
        j.lastWhy = why;
        if (j.queued == 0 && j.kind == 0) {
            j.failed += static_cast<int>(j.regions.size() - j.pos);
            j.pos = j.regions.size();
            break;
        }
        if (++j.retries <= kMaxRetries) {
            j.retryAt = now + kRetryDelay;
            break;
        }
        ++j.failed;
        ++j.pos;
        j.kind = 0;
        j.retries = 0;
    }
    if (j.pos >= j.regions.size()) {
        j.active = false;
        const std::string who = Name(j.target);
        if (j.failed == 0) gp::ReportEdit(true, "", std::to_string(j.queued) + " countries now " + (j.love ? "like " : "dislike ") + who);
        else if (j.queued == 0) gp::ReportEdit(false, j.lastWhy, j.love ? "Everyone likes you" : "Everyone dislikes you");
        else Toast(ToastKind::Warning, "%d countries updated, %d refused: %s", j.queued, j.failed, j.lastWhy.c_str());
        Refresh(ps, true);
    }
}

void DrawBulk(PageState& ps) {
    w::BeginCard("##bulk");
    w::CardHeader("World opinion", "every country's relations with you, both directions");
    const int player = game::PlayerRegion();
    if (player <= 0) {
        w::Caption("You need a player country for these actions.");
        w::EndCard();
        return;
    }
    const Gate g = Check(edits::kCatDiplomacy, Rule::Own, player);
    BulkJob& j = ps.job;
    if (j.active) {
        const float frac = j.regions.empty() ? 1.0f : static_cast<float>(j.pos) / static_cast<float>(j.regions.size());
        std::string text = std::to_string(j.pos) + " of " + std::to_string(j.regions.size()) + " countries";
        if (j.retries > 0) text += ", waiting for the sync queue";
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - w::ButtonW("Cancel") - w::GapSm());
        w::ProgressBar(frac, text.c_str(), j.love ? theme::Good() : theme::Bad());
        w::SameRow();
        if (w::SecondaryButton("Cancel")) {
            j.active = false;
            Toast(ToastKind::Info, "Stopped after %d countries (edits already queued still apply)", j.queued);
        }
        w::VSpace(w::GapSm());
        w::Caption("Queueing the edits a few at a time. Keep this page open until it finishes.");
    } else {
        const std::string pn = Name(player);
        const size_t n = gp::Regions().size() > 0 ? gp::Regions().size() - 1 : 0;
        const std::string loveL = "Everyone likes " + pn, hateL = "Everyone dislikes " + pn;
        const std::string loveB = "Set diplomatic and civilian relations to +1 and war justification to 0 between " + pn + " and all " +
                                  std::to_string(n) + " other countries, in both directions. This queues " + std::to_string(n * 3) + " edits.";
        const std::string hateB = "Set diplomatic and civilian relations to -1 and war justification to 1 between " + pn + " and all " +
                                  std::to_string(n) + " other countries, in both directions. Expect wars to follow.";
        ImGui::BeginDisabled(!g.ok);
        if (ConfirmButton(loveL.c_str(), loveL.c_str(), loveB.c_str())) StartBulk(ps, true);
        Tip(g);
        w::SameRow();
        if (w::DangerButton(hateL.c_str(), hateB.c_str())) StartBulk(ps, false);
        Tip(g);
        ImGui::EndDisabled();
    }
    w::EndCard();
}

// ---------------------------------------------------------------- page
void DrawDiplomacy() {
    PageState& ps = St();
    EnsurePair(ps);
    StepBulk(ps);
    Refresh(ps, false);
    if (ps.a <= 0 || ps.b <= 0) {
        w::EmptyState("Not enough countries", "Diplomacy needs at least two active countries.");
        return;
    }
    ImGui::PushID("diplomacy");
    DrawPair(ps);
    w::CardGap();
    DrawRelations(ps);
    w::CardGap();
    DrawWarPeace(ps);
    w::CardGap();
    DrawTreaties(ps);
    w::CardGap();
    DrawStanding(ps);
    w::CardGap();
    DrawProtections(ps);
    w::CardGap();
    DrawGlobal(ps);
    w::CardGap();
    DrawBulk(ps);
    if (game::IsMultiplayer()) {
        w::VSpace(w::GapSm());
        w::Caption("Multiplayer: edits apply on every player's game at the next lockstep tick, so values update a moment later.");
    }
    ImGui::PopID();
}

bool DiplomacyAvailable() { return game::InGame() && game::Caps().read; }

} // namespace

void RegisterDiplomacyPage() {
    RegisterPage(Page{"diplomacy", "Diplomacy", "Game", "Relations, treaties, war and peace", &DrawDiplomacy, &DiplomacyAvailable});
}

} // namespace sc::ui
