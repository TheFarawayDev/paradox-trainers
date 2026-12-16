// Nation > Government (FEATURES_SPEC 2.4): a country picker with a summary, then Leader and cabinet
// (G1-G4, G6), Government type (G5), Elections (G15), AI behaviour (G7), Military posture (G8 DEFCON,
// G9 AI initiative / rules of engagement), Conquest presets (G10) and Identity (G11-G14).
// Every change is an sc::edits command (or a persistent modifier through edits::SetRegionMods /
// SetRegionModValue); nothing here writes game memory.
#include "ui/ui.h"
#include "core/core.h"
#include "game/game.h"
#include "game/edits.h"
#include "game/mods.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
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
bool RegionCombo(const char* id, int* region, float width, const char* noneLabel);
bool ContainsNoCase(std::string_view hay, const char* needle);
} // namespace sc::ui::gp

namespace sc::ui {
void RegisterGovernmentPage();

namespace {

constexpr int kStances = 5, kAgendas = 10, kDomains = 4;
constexpr int kMaxElectionDays = 3650;
constexpr uint32_t kPersonDead = 2, kPersonHeadOfState = 4, kPersonExcluded = 8;
constexpr const char* kDomainLabels[kDomains] = {"Land initiative", "Air initiative", "Sea initiative", "Other initiative"};
constexpr const char* kDomainWords[kDomains] = {"land", "air", "sea", "other"};
constexpr const char* kDefconLabels[5] = {"5", "4", "3", "2", "1"};   // index = stored value v (DEFCON 5 - v)
constexpr const char* kConquestLabels[3] = {"Annex", "Colonize", "Liberate"};
constexpr const char* kConquestVerbs[3] = {"annex", "colonize", "liberate"};
constexpr const char* kLeaderModes[2] = {"Game rules", "Direct"};
constexpr const char* kGovModes[2] = {"Full change", "Type only"};
constexpr const char* kDeptLabels[edits::kCabinetSize] = {"Department 1", "Department 2", "Department 3",
                                                          "Department 4", "Department 5", "Department 6"};
constexpr const char* kMonths[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

// ------------------------------------------------------------------ state
struct PageState {
    int    region = 0;
    double at = -1.0, flagsAt = -1.0;
    int    flagsFor = -1;

    edits::GovernmentInfo           gov;
    std::vector<edits::PersonInfo>  leaders;     // living leader candidates
    std::vector<edits::PersonInfo>  ministers;   // eligible minister candidates (not in this cabinet)
    std::map<int, edits::PersonInfo> seated;     // leader, opposition and cabinet of 'region'
    std::vector<int>                govTypes;
    std::vector<std::string>        govNames;
    std::vector<uint16_t>           flags;
    std::vector<std::string>        flagNames;
    std::vector<std::string>        stanceNames, agendaNames;
    std::vector<int>                humans;      // runtime indices played by people (local + peers)

    // drafts (reset when the country changes; clean drafts follow the live values)
    int  draftFor = -1;
    int  leaderPick = 0, leaderMode = edits::kLeaderNative;
    int  dept = 0, ministerPick = 0;
    int  govPick = 0, govMode = edits::kGovFull;
    bool govEffects = true;
    int  electionDays = 0;
    bool electionDirty = false;
    int  stance = 0, agenda = 0;
    bool stanceDirty = false, agendaDirty = false;
    int  defcon = 0;
    bool defconDirty = false;
    int  init[kDomains] = {};
    bool initDirty[kDomains] = {};
    int  conquestTarget = 0, conquestChoice = edits::kConquestColonize;
    bool conquestDirty = false;
    int  identityTarget = 0;
    char name[64] = {};
    bool nameDirty = false;
    int  flagPick = 0;
    bool flagDirty = false;
    float color[3] = {};
    char  colorHex[8] = {};
    bool  colorDirty = false;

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

// ------------------------------------------------------------------ small helpers
std::string Name(int region) { return gp::RegionNameCached(region); }

std::string PersonText(const edits::PersonInfo& p) { return p.name.empty() ? "Person " + std::to_string(p.index) : p.name; }

std::string PersonName(const PageState& ps, int person) {
    if (person <= 0) return "Vacant";
    if (auto it = ps.seated.find(person); it != ps.seated.end()) return PersonText(it->second);
    edits::PersonInfo p;
    return edits::ReadPerson(person, p) ? PersonText(p) : "Person " + std::to_string(person);
}

// Day count from 1970-01-01 for a civil date and back (proleptic Gregorian), used to turn the
// election day number into a calendar date relative to the game's current date.
int64_t DaysFromCivil(int y, int m, int d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const int64_t yoe = y - era * 400;
    const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

std::string CivilText(int64_t z) {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const int64_t doe = z - era * 146097;
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int64_t mp = (5 * doy + 2) / 153;
    const int d = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
    const int m = static_cast<int>(mp < 10 ? mp + 3 : mp - 9);
    const int64_t y = yoe + era * 400 + (m <= 2);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%d %s %lld", d, kMonths[m - 1], static_cast<long long>(y));
    return buf;
}

// Days until the next election (day numbers share the game clock's unit), or INT32_MIN when none.
int ElectionInDays(const edits::GovernmentInfo& g) {
    if (g.electionDate <= 0) return INT32_MIN;
    const int64_t d = static_cast<int64_t>(g.electionDate) - game::DayNumber();
    if (d < -36500 || d > 36500) return INT32_MIN;   // not a day number: treat as unscheduled
    return static_cast<int>(d);
}

std::string ElectionText(const edits::GovernmentInfo& g) {
    const int days = ElectionInDays(g);
    if (days == INT32_MIN) return "Not scheduled";
    const game::Date now = game::CurrentDate();
    const std::string date = CivilText(DaysFromCivil(now.year, now.month, now.day) + days);
    if (days <= 0) return date + ", due now";
    return date + ", in " + w::Number(days) + (days == 1 ? " day" : " days");
}

ImVec4 ColorOf(uint32_t argb) {
    return ImVec4(static_cast<float>((argb >> 16) & 0xFF) / 255.0f, static_cast<float>((argb >> 8) & 0xFF) / 255.0f,
                  static_cast<float>(argb & 0xFF) / 255.0f, 1.0f);
}

uint32_t ArgbOf(const float c[3]) {
    auto ch = [](float v) { return static_cast<uint32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    return 0xFF000000u | (ch(c[0]) << 16) | (ch(c[1]) << 8) | ch(c[2]);
}

void ColorToHex(PageState& ps) { std::snprintf(ps.colorHex, sizeof(ps.colorHex), "%06X", ArgbOf(ps.color) & 0xFFFFFFu); }

bool HexToColor(const char* hex, float out[3]) {
    if (std::strlen(hex) != 6) return false;
    unsigned v = 0;
    for (const char* p = hex; *p; ++p) {
        const char c = *p;
        const int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
        if (d < 0) return false;
        v = v * 16 + static_cast<unsigned>(d);
    }
    const ImVec4 c = ColorOf(v);
    out[0] = c.x;
    out[1] = c.y;
    out[2] = c.z;
    return true;
}

std::string ColorText(uint32_t argb) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "#%06X", argb & 0xFFFFFFu);
    return buf;
}

// ------------------------------------------------------------------ refresh
void RefreshFlags(PageState& ps, bool force) {
    const double now = NowSeconds();
    if (!force && ps.flagsAt >= 0.0 && now - ps.flagsAt < 5.0) return;
    ps.flagsAt = now;
    std::map<uint16_t, int> owner;
    for (const gp::RegionRow& r : gp::Regions()) {
        edits::GovernmentInfo gi;
        if (edits::ReadGovernment(r.index, gi) && gi.flag && !owner.count(gi.flag)) owner[gi.flag] = r.index;
    }
    ps.flags = edits::FlagsInUse();
    ps.flagNames.clear();
    for (uint16_t f : ps.flags) {
        std::string label = "Flag " + std::to_string(f);
        if (auto it = owner.find(f); it != owner.end()) label += ", used by " + Name(it->second);
        ps.flagNames.push_back(std::move(label));
    }
}

void ResetDrafts(PageState& ps) {
    ps.leaderPick = 0;
    ps.leaderMode = edits::kLeaderNative;
    ps.dept = 0;
    ps.ministerPick = 0;
    ps.govPick = 0;
    ps.govMode = edits::kGovFull;
    ps.govEffects = true;
    ps.electionDirty = ps.stanceDirty = ps.agendaDirty = ps.defconDirty = false;
    for (bool& d : ps.initDirty) d = false;
    ps.conquestTarget = 0;
    ps.conquestChoice = edits::kConquestColonize;
    ps.conquestDirty = false;
    ps.identityTarget = 0;
    ps.nameDirty = ps.flagDirty = ps.colorDirty = false;
    ps.draftFor = ps.region;
}

void SyncDrafts(PageState& ps) {
    const edits::GovernmentInfo& g = ps.gov;
    if (!ps.govPick || std::find(ps.govTypes.begin(), ps.govTypes.end(), ps.govPick) == ps.govTypes.end())
        ps.govPick = std::find(ps.govTypes.begin(), ps.govTypes.end(), g.govType) != ps.govTypes.end() ? g.govType
                                                                                                        : (ps.govTypes.empty() ? 0 : ps.govTypes.front());
    if (!ps.electionDirty) {
        const int d = ElectionInDays(g);
        ps.electionDays = d == INT32_MIN ? 365 : std::clamp(d, 0, kMaxElectionDays);
    }
    if (!ps.stanceDirty) ps.stance = std::max(0, g.aiStance);
    if (!ps.agendaDirty) ps.agenda = std::max(0, g.aiAgenda);
    if (!ps.defconDirty) ps.defcon = std::clamp(g.defcon, 0, 4);
    for (int i = 0; i < kDomains; ++i)
        if (!ps.initDirty[i]) ps.init[i] = std::clamp(g.initiative[i], 0, 100);
    if (!ps.conquestDirty && ps.conquestTarget > 0) {
        const int c = edits::ConquestChoiceOf(ps.region, ps.conquestTarget);
        if (c >= 0) ps.conquestChoice = c;
    }
    if (!ps.nameDirty) std::snprintf(ps.name, sizeof(ps.name), "%s", g.displayName.c_str());
    if (!ps.flagDirty) ps.flagPick = g.flag;
    if (!ps.colorDirty) {
        const ImVec4 c = ColorOf(g.color);
        ps.color[0] = c.x;
        ps.color[1] = c.y;
        ps.color[2] = c.z;
        ColorToHex(ps);
    }
}

void Refresh(PageState& ps, bool force) {
    const double now = NowSeconds();
    const std::vector<gp::RegionRow>& regions = gp::Regions();
    if (ps.region <= 0 || !game::RegionActive(ps.region)) {
        const int player = game::PlayerRegion();
        ps.region = game::RegionActive(player) ? player : (regions.empty() ? 0 : regions.front().index);
        force = true;
    }
    if (ps.draftFor != ps.region) {
        ResetDrafts(ps);
        force = true;
    }
    if (!force && ps.at >= 0.0 && now - ps.at < 0.5) return;
    ps.at = now;
    if (ps.region <= 0) return;

    edits::ReadGovernment(ps.region, ps.gov);
    ps.seated.clear();
    auto seat = [&](int person) {
        edits::PersonInfo p;
        if (person > 0 && !ps.seated.count(person) && edits::ReadPerson(person, p)) ps.seated[person] = p;
    };
    seat(ps.gov.leader);
    seat(ps.gov.opposition);
    for (int d = 0; d < edits::kCabinetSize; ++d) seat(ps.gov.cabinet[d]);

    ps.leaders.clear();
    for (edits::PersonInfo& p : edits::People(2))
        if (!(p.flags & kPersonDead) && p.index != ps.gov.leader) ps.leaders.push_back(std::move(p));
    ps.ministers.clear();
    for (edits::PersonInfo& p : edits::People(0)) {
        if (p.flags & (kPersonDead | kPersonHeadOfState | kPersonExcluded)) continue;
        if (std::find(std::begin(ps.gov.cabinet), std::end(ps.gov.cabinet), p.index) != std::end(ps.gov.cabinet)) continue;
        ps.ministers.push_back(std::move(p));
    }
    ps.govTypes.clear();
    ps.govNames.clear();
    for (int t = 1, n = edits::GovTypeCount(); t <= n; ++t)
        if (edits::GovTypeValid(t)) {
            ps.govTypes.push_back(t);
            ps.govNames.push_back(edits::GovTypeName(t));
        }
    if (ps.stanceNames.empty() || force) {
        ps.stanceNames.clear();
        ps.agendaNames.clear();
        for (int i = 0; i < kStances; ++i) ps.stanceNames.push_back(edits::AiStanceName(i));
        for (int i = 0; i < kAgendas; ++i) ps.agendaNames.push_back(edits::AiAgendaName(i));
    }
    ps.humans.clear();
    if (game::RegionActive(game::PlayerRegion())) ps.humans.push_back(game::PlayerRegion());
    for (const game::NetPeer& p : game::NetPeers())
        if (p.region > 0 && game::RegionActive(p.region) &&
            std::find(ps.humans.begin(), ps.humans.end(), static_cast<int>(p.region)) == ps.humans.end())
            ps.humans.push_back(p.region);
    RefreshFlags(ps, ps.flagsFor != ps.region);
    ps.flagsFor = ps.region;
    SyncDrafts(ps);
}

// ------------------------------------------------------------------ gating
struct Gate {
    bool        ok = true;
    std::string why;
};

bool SigsOk(std::initializer_list<const char*> names) {
    for (const char* n : names)
        if (!sigs::Ok(n)) return false;
    return true;
}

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

bool ApplyButton(const char* id, bool dirty, const Gate& g) {
    ImGui::PushID(id);
    const bool pressed = GatedButton("Apply", dirty ? w::ButtonKind::Primary : w::ButtonKind::Secondary, w::FormActionW(), g, dirty);
    ImGui::PopID();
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
    for (const char* l : {"Appoint", "Remove", "Change", "Set", "Call now", "Apply", "Turn on", "Turn off", "Rename", "Adopt", "Revert"})
        wmax = std::max(wmax, w::ButtonW(l));
    return wmax;
}

void Report(bool ok, const std::string& why, const std::string& what) { gp::ReportEdit(ok, why, what); }

void SendModFlag(PageState& ps, uint32_t flag, bool on, const char* what) {
    std::string why;
    const bool ok = edits::SetRegionMods(ps.region, on ? flag : 0u, on ? 0u : flag, &why);
    Report(ok, why, std::string(what) + (on ? " enabled for " : " disabled for ") + Name(ps.region));
}

bool SendModValue(PageState& ps, int which, double value, const std::string& what) {
    std::string why;
    const bool ok = edits::SetRegionModValue(ps.region, which, value, &why);
    if (!ok) Report(false, why, what);
    return ok;
}

// ------------------------------------------------------------------ pickers
char g_personFilter[64] = {};

// Searchable person combo (kit style). Width = the form's value column / SetNextItemWidth.
bool PersonCombo(const char* id, int* person, const std::vector<edits::PersonInfo>& list, const char* noneLabel) {
    std::string preview = noneLabel;
    for (const edits::PersonInfo& p : list)
        if (p.index == *person) preview = PersonText(p);
    ImGui::SetNextWindowSizeConstraints(ImVec2(std::max(ImGui::CalcItemWidth(), w::Px(240)), 0.0f), ImVec2(FLT_MAX, FLT_MAX));
    bool changed = false;
    if (w::BeginCombo(id, preview.c_str(), ImGuiComboFlags_HeightLargest)) {
        if (ImGui::IsWindowAppearing()) {
            g_personFilter[0] = '\0';
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(-FLT_MIN);
        w::SearchBox("##personsearch", g_personFilter, sizeof(g_personFilter), "Search people");
        w::VSpace(w::Px(w::tok::kSpace1));
        std::vector<const edits::PersonInfo*> rows;
        for (const edits::PersonInfo& p : list)
            if (gp::ContainsNoCase(p.name, g_personFilter)) rows.push_back(&p);
        if (ImGui::BeginChild("##personlist", ImVec2(0.0f, w::Px(280)), ImGuiChildFlags_None)) {
            ImGuiListClipper clip;
            clip.Begin(static_cast<int>(rows.size()));
            while (clip.Step()) {
                for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
                    const edits::PersonInfo& p = *rows[static_cast<size_t>(i)];
                    ImGui::PushID(p.index);
                    const std::string label = PersonText(p) + " (age " + std::to_string(p.age) + ")";
                    if (w::ComboItem(label.c_str(), *person == p.index)) {
                        if (*person != p.index) changed = true;
                        *person = p.index;
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::PopID();
                }
            }
            if (rows.empty()) w::Muted(list.empty() ? "Nobody is available." : "Nobody matches the search.");
        }
        ImGui::EndChild();
        w::EndCombo();
    }
    return changed;
}

// Combo over a value list (government types, flags) by value; labels parallel to values.
template <class T>
bool ValueCombo(const char* id, int* value, const std::vector<T>& values, const std::vector<std::string>& labels, const char* empty) {
    std::string preview = empty;
    for (size_t i = 0; i < values.size(); ++i)
        if (static_cast<int>(values[i]) == *value) preview = labels[i];
    bool changed = false;
    if (w::BeginCombo(id, preview.c_str(), ImGuiComboFlags_HeightLarge)) {
        for (size_t i = 0; i < values.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            const bool sel = static_cast<int>(values[i]) == *value;
            if (w::ComboItem(labels[i].c_str(), sel)) {
                if (!sel) changed = true;
                *value = static_cast<int>(values[i]);
            }
            if (sel && ImGui::IsWindowAppearing()) ImGui::SetScrollHereY();
            ImGui::PopID();
        }
        w::EndCombo();
    }
    return changed;
}

bool NameCombo(const char* id, int* current, const std::vector<std::string>& names) {
    std::vector<const char*> items;
    for (const std::string& n : names) items.push_back(n.c_str());
    return w::Combo(id, current, items.data(), static_cast<int>(items.size()));
}

// ------------------------------------------------------------------ country + summary
void DrawCountry(PageState& ps) {
    const int player = game::PlayerRegion();
    const edits::GovernmentInfo& g = ps.gov;
    w::BeginCard("##gov_country");
    const float pickW = std::min(w::Px(260), std::floor(ImGui::GetContentRegionAvail().x * 0.45f));
    const bool showMine = player > 0 && game::RegionActive(player);
    w::BeginCardHeader(Name(ps.region).c_str(), nullptr);
    if (ps.region == player) w::Badge("Your country", theme::Accent());
    w::CardHeaderRight();
    int pick = ps.region;
    if (gp::RegionCombo("##gov_region", &pick, pickW, nullptr) && pick > 0) ps.region = pick;
    if (showMine) {
        w::SameRow();
        ImGui::BeginDisabled(ps.region == player);
        if (w::SecondaryButton("My country")) ps.region = player;
        ImGui::EndDisabled();
    }
    w::EndCardHeader();

    const std::string leader = g.leader > 0 ? PersonName(ps, g.leader) : std::string("None");
    std::string leaderSub;
    if (auto it = ps.seated.find(g.leader); it != ps.seated.end()) leaderSub = "Age " + std::to_string(it->second.age);
    const std::string govName = g.govType > 0 ? edits::GovTypeName(g.govType) : std::string("Unknown");
    const int days = ElectionInDays(g);
    const std::string govSub = days == INT32_MIN ? std::string("No election scheduled")
                                                 : days <= 0 ? std::string("Election due now")
                                                             : "Election in " + w::Number(days) + (days == 1 ? " day" : " days");
    const std::string stance = g.aiStance >= 0 ? edits::AiStanceName(g.aiStance) : std::string("Unknown");
    const std::string agenda = g.aiAgenda >= 0 ? "Agenda: " + edits::AiAgendaName(g.aiAgenda) : std::string();
    const std::string defcon = g.defcon >= 0 ? "DEFCON " + std::to_string(5 - g.defcon) : std::string("Unknown");
    const std::string atWar = g.defcon >= 0 ? (g.defcon >= 3 ? "Ready for war" : g.defcon == 0 ? "Peacetime" : "Raised readiness") : std::string();

    const bool four = ImGui::GetContentRegionAvail().x >= w::Px(1000);
    struct Tile { const char* label; const std::string* value; const std::string* sub; };
    const Tile tiles[4] = {{"Head of state", &leader, &leaderSub},
                           {"Government", &govName, &govSub},
                           {"AI stance", &stance, &agenda},
                           {"Military readiness", &defcon, &atWar}};
    for (int row = 0; row < (four ? 1 : 2); ++row) {
        if (row > 0) w::VSpace(w::Gap());
        if (w::BeginColumns(row == 0 ? "##gov_tiles_a" : "##gov_tiles_b", four ? 4 : 2)) {
            for (int k = row * (four ? 4 : 2); k < (row + 1) * (four ? 4 : 2); ++k) {
                w::NextColumn();
                w::Stat(tiles[k].label, tiles[k].value->c_str(), tiles[k].sub->c_str());
            }
            w::EndColumns();
        }
    }
    w::EndCard();
}

// ------------------------------------------------------------------ leader and cabinet (G1-G4, G6)
void DrawCabinet(PageState& ps) {
    const edits::GovernmentInfo& g = ps.gov;
    const std::string country = Name(ps.region);
    const bool people = SigsOk({"people_table", "people_count"});
    const Gate gLeader = CanEdit(people && (ps.leaderMode == edits::kLeaderDirect || sigs::Ok("change_government")),
                                 edits::kCatGovernment, edits::Rule::Own, ps.region);
    const Gate gKill = CanEdit(people && sigs::Ok("rebuild_government"), edits::kCatGovernment, edits::Rule::Host, ps.region);
    const Gate gMinister = CanEdit(people && sigs::Ok("off_cabinet_person"), edits::kCatGovernment, edits::Rule::Own, ps.region);
    const Gate gRebuild = CanEdit(sigs::Ok("rebuild_government"), edits::kCatGovernment, edits::Rule::Own, ps.region);

    w::BeginCard("##gov_cabinet");
    w::CardHeader("Leader and cabinet", HintIfFits("Leader and cabinet", "head of state, opposition and ministers", 0.0f));
    w::BeginForm("##leader_form", ActW());
    const auto personLine = [&](int person) {
        if (person <= 0) return std::string("None");
        std::string s = PersonName(ps, person);
        if (auto it = ps.seated.find(person); it != ps.seated.end()) s += ", age " + std::to_string(it->second.age);
        return s;
    };
    w::FormText("Head of state", personLine(g.leader).c_str());
    w::FormText("Opposition leader", personLine(g.opposition).c_str(), g.opposition > 0 ? ImVec4(0, 0, 0, 0) : theme::TextMuted());

    w::FormRow("New leader", "Living leader candidates of the scenario.");
    ImGui::BeginDisabled(!gLeader.ok);
    PersonCombo("##leader_pick", &ps.leaderPick, ps.leaders, "Choose a person");
    ImGui::EndDisabled();
    DisabledTip(gLeader);
    w::FormAction();
    if (GatedButton("Appoint", w::ButtonKind::Primary, w::FormActionW(), gLeader, ps.leaderPick > 0)) {
        std::string why;
        const std::string who = PersonName(ps, ps.leaderPick);
        const bool ok = edits::SetLeader(ps.region, ps.leaderPick, ps.leaderMode, &why);
        Report(ok, why, who + " appointed leader of " + country);
        if (ok) ps.leaderPick = 0;
    }
    w::FormRow("Method", "Game rules runs the game's own change of leader, so the cabinet and AI stance follow. "
                         "Direct only replaces the head of state.");
    ImGui::BeginDisabled(!gLeader.ok && people);
    w::Segmented("##leader_mode", &ps.leaderMode, kLeaderModes, 2);
    ImGui::EndDisabled();

    w::FormRow("Remove leader", "Host only. The leader dies and the game forms a new government.");
    w::Muted(g.leader > 0 ? "The game picks a successor" : "There is no leader");
    w::FormAction();
    if (ConfirmButton("Remove", w::FormActionW(), w::ButtonKind::Danger, gKill, g.leader > 0, "Remove the leader?",
                      PersonName(ps, g.leader) + " dies and " + country + " forms a new government. This cannot be undone.",
                      "Remove leader")) {
        std::string why;
        Report(edits::KillLeader(ps.region, &why), why, "Leader of " + country + " removed");
    }
    w::EndForm();

    // Cabinet table (department names are not mapped yet: numbered, with the raw specialty mask).
    w::VSpace(w::Gap());
    if (w::BeginTable("##cabinet", 4, 0, 0.0f, true)) {
        w::TableColumn("Department", -1.0f);
        w::TableColumn("Minister", -2.0f);
        w::TableColumn("Age", -0.6f, w::Align::Right);
        w::TableColumn("Specialty", -0.8f, w::Align::Right);
        w::TableHeaders();
        for (int d = 0; d < edits::kCabinetSize; ++d) {
            ImGui::PushID(d);
            w::TableRow();
            ImGui::TableNextColumn();
            w::CellText(kDeptLabels[d]);
            const int person = g.cabinet[d];
            const auto it = ps.seated.find(person);
            ImGui::TableNextColumn();
            if (person > 0) w::CellText(PersonName(ps, person).c_str());
            else w::CellText("Vacant", theme::TextMuted());
            ImGui::TableNextColumn();
            w::CellMono(it != ps.seated.end() ? std::to_string(it->second.age).c_str() : "-", theme::TextMuted());
            ImGui::TableNextColumn();
            char mask[16] = "-";
            if (it != ps.seated.end()) std::snprintf(mask, sizeof(mask), "0x%02X", it->second.specialty);
            w::CellMono(mask, theme::TextMuted());
            ImGui::PopID();
        }
        w::EndTable();
    }
    w::VSpace(w::GapSm());
    w::Caption("Department names are not identified yet, so departments are numbered. Specialty shows the raw mask.");

    w::VSpace(w::Gap());
    w::BeginForm("##minister_form", ActW());
    w::FormRow("Department");
    ImGui::BeginDisabled(!gMinister.ok);
    w::Combo("##dept", &ps.dept, kDeptLabels, edits::kCabinetSize);
    ImGui::EndDisabled();
    DisabledTip(gMinister);
    w::FormRow("New minister", "Living minister candidates who are not heads of state and not in this cabinet.");
    ImGui::BeginDisabled(!gMinister.ok);
    PersonCombo("##minister_pick", &ps.ministerPick, ps.ministers, "Choose a person");
    ImGui::EndDisabled();
    DisabledTip(gMinister);
    w::FormAction();
    ImGui::PushID("minister");
    if (GatedButton("Appoint", w::ButtonKind::Primary, w::FormActionW(), gMinister, ps.ministerPick > 0)) {
        std::string why;
        const std::string who = PersonName(ps, ps.ministerPick);
        const bool ok = edits::AppointMinister(ps.region, ps.dept, ps.ministerPick, &why);
        Report(ok, why, who + " appointed to " + kDeptLabels[ps.dept] + " of " + country);
        if (ok) ps.ministerPick = 0;
    }
    ImGui::PopID();
    w::EndForm();

    w::VSpace(w::Gap());
    bool reshuffle = false, rebuild = false;
    w::BeginButtonRow(2, false, true);
    ImGui::BeginDisabled(!gRebuild.ok);
    reshuffle = w::RowButton("Reshuffle ministers");
    rebuild = w::RowButton("Form new government");
    ImGui::EndDisabled();
    DisabledTip(gRebuild);
    w::EndButtonRow();
    if (reshuffle) ImGui::OpenPopup("##reshuffle");
    if (rebuild) ImGui::OpenPopup("##rebuild");
    if (w::BeginDialog("##reshuffle", "Reshuffle ministers?")) {
        w::DialogText(("The game picks new ministers for " + country + ". The head of state stays.").c_str());
        if (w::DialogActions("Reshuffle") == w::DialogResult::Confirm) {
            std::string why;
            Report(edits::ReshuffleCabinet(ps.region, true, &why), why, "Ministers of " + country + " reshuffled");
        }
        w::EndDialog();
    }
    if (w::BeginDialog("##rebuild", "Form a new government?")) {
        w::DialogText(("The game rebuilds the whole government of " + country + ", which can include a new head of state.").c_str());
        if (w::DialogActions("Form government") == w::DialogResult::Confirm) {
            std::string why;
            Report(edits::ReshuffleCabinet(ps.region, false, &why), why, "New government formed in " + country);
        }
        w::EndDialog();
    }
    w::EndCard();
}

// ------------------------------------------------------------------ government type (G5)
void DrawGovType(PageState& ps) {
    const std::string country = Name(ps.region);
    const bool sig = ps.govMode == edits::kGovLight ? sigs::Ok("rebuild_government") : sigs::Ok("change_government");
    const Gate g = CanEdit(sig, edits::kCatGovernment, edits::Rule::Own, ps.region);

    w::BeginCard("##gov_type");
    w::CardHeader("Government type", HintIfFits("Government type", "types used in this scenario", 0.0f));
    w::BeginForm("##govtype_form", ActW());
    w::FormText("Current", ps.gov.govType > 0 ? edits::GovTypeName(ps.gov.govType).c_str() : "Unknown");
    w::FormRow("New type", "Only government types that some country uses in this scenario are offered.");
    ImGui::BeginDisabled(!g.ok);
    ValueCombo("##govtype", &ps.govPick, ps.govTypes, ps.govNames, "No type available");
    ImGui::EndDisabled();
    DisabledTip(g);
    w::FormAction();
    const bool changed = ps.govPick > 0 && ps.govPick != ps.gov.govType;
    const std::string newName = ps.govPick > 0 ? edits::GovTypeName(ps.govPick) : std::string();
    const std::string body = ps.govMode == edits::kGovFull
                                 ? country + " becomes a " + newName + ". The game also schedules the next election and may end colony status."
                                 : country + " becomes a " + newName + " and its cabinet is rebuilt. No other effects.";
    if (ConfirmButton("Change", w::FormActionW(), w::ButtonKind::Primary, g, changed, "Change the government?", body, "Change")) {
        std::string why;
        const bool fx = ps.govMode == edits::kGovFull && ps.govEffects;
        Report(edits::ChangeGovernment(ps.region, ps.govPick, ps.govMode, fx, &why), why,
               "Government of " + country + " changed to " + newName);
    }
    w::FormRow("Method", "Full change runs the game's own change of government (experimental: side effects are only partly "
                         "known). Type only writes the type and rebuilds the cabinet.");
    w::Segmented("##govmode", &ps.govMode, kGovModes, 2);
    w::FormRow("Side effects", "Approval and stability effects of the change. Full change only.");
    ImGui::BeginDisabled(ps.govMode != edits::kGovFull);
    w::Toggle("Apply the game's effects##fx", &ps.govEffects);
    ImGui::EndDisabled();
    w::EndForm();
    w::EndCard();
}

// ------------------------------------------------------------------ elections (G15)
void DrawElections(PageState& ps) {
    const std::string country = Name(ps.region);
    const Gate gDate = CanEdit(game::FindField("CVP", "electiondate") != nullptr, edits::kCatCountries, edits::Rule::Own, ps.region);
    const Gate gCall = CanEdit(SigsOk({"world_off_govtype_table", "current_day", "off_electiondate"}), edits::kCatCheats, edits::Rule::Own,
                               ps.region);
    const bool scheduled = ElectionInDays(ps.gov) != INT32_MIN;

    w::BeginCard("##gov_elections");
    w::CardHeader("Elections");
    w::BeginForm("##election_form", ActW());
    w::FormText("Next election", ElectionText(ps.gov).c_str(), scheduled ? ImVec4(0, 0, 0, 0) : theme::TextMuted());
    w::FormRow("Days until election", "Moves the next election. Countries that do not hold elections ignore the date.");
    ImGui::BeginDisabled(!gDate.ok);
    int days = ps.electionDays;
    if (w::InputInt("##election_days", &days, 0, kMaxElectionDays)) {
        ps.electionDays = days;
        ps.electionDirty = true;
    }
    ImGui::EndDisabled();
    DisabledTip(gDate);
    w::FormAction();
    if (GatedButton("Set", ps.electionDirty ? w::ButtonKind::Primary : w::ButtonKind::Secondary, w::FormActionW(), gDate, ps.electionDirty)) {
        std::string why;
        const double day = static_cast<double>(game::DayNumber()) + ps.electionDays;
        const bool ok = edits::SetRegionField(ps.region, "electiondate", 0, day, &why);
        Report(ok, why, "Next election of " + country + " set to " + w::Number(ps.electionDays) + " days from now");
        if (ok) ps.electionDirty = false;
    }
    w::FormRow("Call elections", "Holds an election today. Only for governments that hold elections.");
    w::Muted("Election held today");
    w::FormAction();
    if (ConfirmButton("Call now", w::FormActionW(), w::ButtonKind::Secondary, gCall, true, "Call elections?",
                      country + " holds an election today. The result can change the head of state and the government.", "Call elections")) {
        std::string why;
        Report(edits::Democracy(ps.region, &why), why, "Elections called in " + country);
    }
    w::EndForm();
    w::EndCard();
}

// ------------------------------------------------------------------ AI behaviour (G7)
void DrawAiBehaviour(PageState& ps) {
    const std::string country = Name(ps.region);
    const Gate g = CanEdit(sigs::Ok("off_ai_stance"), edits::kCatGovernment, edits::Rule::Own, ps.region);
    const Gate gLock = CanEdit(sigs::Ok("off_ai_stance"), edits::kCatModifiers, edits::Rule::Own, ps.region);
    const mods::RegionMods* m = ModsFor(ps, ps.region);
    const bool locked = m && (m->flags & mods::kModLockStance);

    w::BeginCard("##gov_ai");
    w::CardHeader("AI behaviour", HintIfFits("AI behaviour", "how the computer runs this country", 0.0f));
    w::BeginForm("##ai_form", ActW());
    const auto apply = [&](int stance, int agenda, const std::string& what) {
        std::string why;
        const bool ok = edits::SetAiStance(ps.region, stance, agenda, &why);
        Report(ok, why, what);
        if (ok && locked) {
            if (stance >= 0) SendModValue(ps, edits::kModValStance, stance, "Locked AI stance");
            if (agenda >= 0) SendModValue(ps, edits::kModValAgenda, agenda, "Locked AI agenda");
        }
        return ok;
    };
    w::FormRow("Stance", "The AI's general attitude towards other countries.");
    ImGui::BeginDisabled(!g.ok);
    if (NameCombo("##stance", &ps.stance, ps.stanceNames)) ps.stanceDirty = ps.stance != ps.gov.aiStance;
    ImGui::EndDisabled();
    DisabledTip(g);
    w::FormAction();
    if (ApplyButton("stance", ps.stanceDirty, g) &&
        apply(ps.stance, -1, "AI stance of " + country + " set to " + ps.stanceNames[static_cast<size_t>(ps.stance)]))
        ps.stanceDirty = false;
    w::FormRow("Agenda", "The AI's long-term priority.");
    ImGui::BeginDisabled(!g.ok);
    if (NameCombo("##agenda", &ps.agenda, ps.agendaNames)) ps.agendaDirty = ps.agenda != ps.gov.aiAgenda;
    ImGui::EndDisabled();
    DisabledTip(g);
    w::FormAction();
    if (ApplyButton("agenda", ps.agendaDirty, g) &&
        apply(-1, ps.agenda, "AI agenda of " + country + " set to " + ps.agendaNames[static_cast<size_t>(ps.agenda)]))
        ps.agendaDirty = false;
    w::FormRow("Keep locked", "Restores this stance and agenda every day. Government changes reset them otherwise.");
    bool lock = locked;
    ImGui::BeginDisabled(!gLock.ok);
    if (w::Toggle("Restore every day##stance_lock", &lock)) {
        if (lock) {
            const bool ok = SendModValue(ps, edits::kModValStance, ps.stance, "Locked AI stance") &&
                            SendModValue(ps, edits::kModValAgenda, ps.agenda, "Locked AI agenda");
            if (ok) SendModFlag(ps, mods::kModLockStance, true, "AI stance lock");
        } else {
            SendModFlag(ps, mods::kModLockStance, false, "AI stance lock");
        }
    }
    ImGui::EndDisabled();
    DisabledTip(gLock);
    w::EndForm();
    w::EndCard();
}

// ------------------------------------------------------------------ military posture (G8, G9)
void DrawPosture(PageState& ps) {
    const std::string country = Name(ps.region);
    const Gate gDef = CanEdit(SigsOk({"off_defcon", "defcon_war_mask"}), edits::kCatGovernment, edits::Rule::Own, ps.region);
    const Gate gInit = CanEdit(sigs::Ok("off_ai_initiative"), edits::kCatGovernment, edits::Rule::Own, ps.region);
    const Gate gLock = CanEdit(sigs::Ok("off_ai_initiative"), edits::kCatModifiers, edits::Rule::Own, ps.region);
    const mods::RegionMods* m = ModsFor(ps, ps.region);
    const bool locked = m && (m->flags & mods::kModLockInitiative);

    w::BeginCard("##gov_posture");
    w::CardHeader("Military posture", HintIfFits("Military posture", "readiness and rules of engagement", 0.0f));
    w::BeginForm("##posture_form", ActW());
    w::FormRow("DEFCON", "Experimental. 5 is peacetime, 1 is war. In peace the game keeps it at 2 or above; at war it goes no "
                         "higher than 3. The same limit is applied here.");
    ImGui::BeginDisabled(!gDef.ok);
    if (w::Segmented("##defcon", &ps.defcon, kDefconLabels, 5)) ps.defconDirty = ps.defcon != ps.gov.defcon;
    ImGui::EndDisabled();
    DisabledTip(gDef);
    w::FormAction();
    if (ApplyButton("defcon", ps.defconDirty, gDef)) {
        std::string why;
        const bool ok = edits::SetDefcon(ps.region, ps.defcon, &why);
        Report(ok, why, country + " set to DEFCON " + std::to_string(5 - ps.defcon));
        if (ok) ps.defconDirty = false;
    }

    for (int i = 0; i < kDomains; ++i) {
        ImGui::PushID(i);
        w::FormRow(kDomainLabels[i], i == 0 ? "Rules of engagement: how readily the AI commits forces in this domain, 0 to 100." : nullptr);
        ImGui::BeginDisabled(!gInit.ok);
        int v = ps.init[i];
        if (w::SliderInt("##init", &v, 0, 100)) {
            ps.init[i] = v;
            ps.initDirty[i] = v != ps.gov.initiative[i];
        }
        ImGui::EndDisabled();
        DisabledTip(gInit);
        w::FormAction();
        if (ApplyButton("init", ps.initDirty[i], gInit)) {
            std::string why;
            const bool ok = edits::SetAiInitiative(ps.region, static_cast<uint8_t>(1u << i), ps.init[i], &why);
            Report(ok, why, "AI " + std::string(kDomainWords[i]) + " initiative of " + country + " set to " + std::to_string(ps.init[i]));
            if (ok) {
                ps.initDirty[i] = false;
                if (locked) SendModValue(ps, edits::kModValInitiative0 + i, ps.init[i], "Locked AI initiative");
            }
        }
        ImGui::PopID();
    }
    w::FormRow("Keep locked", "Restores these four values every day.");
    bool lock = locked;
    ImGui::BeginDisabled(!gLock.ok);
    if (w::Toggle("Restore every day##init_lock", &lock)) {
        if (lock) {
            const bool same = std::all_of(std::begin(ps.init), std::end(ps.init), [&](int v) { return v == ps.init[0]; });
            bool ok = true;
            if (same) ok = SendModValue(ps, edits::kModValInitiativeAll, ps.init[0], "Locked AI initiative");
            else
                for (int i = 0; i < kDomains && ok; ++i) ok = SendModValue(ps, edits::kModValInitiative0 + i, ps.init[i], "Locked AI initiative");
            if (ok) SendModFlag(ps, mods::kModLockInitiative, true, "AI initiative lock");
        } else {
            SendModFlag(ps, mods::kModLockInitiative, false, "AI initiative lock");
        }
    }
    ImGui::EndDisabled();
    DisabledTip(gLock);
    w::EndForm();
    w::EndCard();
}

// ------------------------------------------------------------------ conquest presets (G10)
void DrawConquest(PageState& ps) {
    const std::string country = Name(ps.region);
    const bool sig = sigs::Ok("off_conquest_choice");
    const Gate g = CanEdit(sig, edits::kCatGovernment, edits::Rule::Own, ps.region);
    const Gate gLock = CanEdit(sig, edits::kCatModifiers, edits::Rule::Own, ps.region);
    const Gate gAll = CanEdit(sig, edits::kCatModifiers, edits::Rule::Host, 0);
    const mods::RegionMods* m = ModsFor(ps, ps.region);
    const bool kept = m && (m->flags & mods::kModAiColonize);

    // AI countries (not played by a person) that already colonize instead of annexing.
    int aiTotal = 0, aiOn = 0;
    for (const gp::RegionRow& r : gp::Regions()) {
        if (std::find(ps.humans.begin(), ps.humans.end(), r.index) != ps.humans.end()) continue;
        ++aiTotal;
        const mods::RegionMods* rm = mods::FindRegion(ps.mods, r.cvp);
        if (rm && (rm->flags & mods::kModAiColonize)) ++aiOn;
    }

    w::BeginCard("##gov_conquest");
    w::CardHeader("Conquest presets", HintIfFits("Conquest presets", "what happens to a country this one conquers", 0.0f));
    w::BeginForm("##conquest_form", ActW());
    w::FormRow("Conquered country");
    ImGui::BeginDisabled(!g.ok);
    if (gp::RegionCombo("##conquest_target", &ps.conquestTarget, 0.0f, "Every country")) {
        ps.conquestDirty = false;
        if (ps.conquestTarget == ps.region) ps.conquestTarget = 0;
        if (ps.conquestTarget > 0) {
            const int c = edits::ConquestChoiceOf(ps.region, ps.conquestTarget);
            if (c >= 0) ps.conquestChoice = c;
        }
    }
    ImGui::EndDisabled();
    DisabledTip(g);
    w::FormRow("Outcome");
    ImGui::BeginDisabled(!g.ok);
    if (w::Segmented("##conquest_choice", &ps.conquestChoice, kConquestLabels, 3)) ps.conquestDirty = true;
    ImGui::EndDisabled();
    DisabledTip(g);
    w::FormAction();
    const bool canApply = ps.conquestDirty || ps.conquestTarget == 0;
    if (ApplyButton("conquest", canApply, g)) {
        std::string why;
        const std::string target = ps.conquestTarget > 0 ? Name(ps.conquestTarget) : std::string("every country");
        const bool ok = edits::SetConquestChoice(ps.region, ps.conquestTarget, ps.conquestChoice, &why);
        Report(ok, why, country + " will " + kConquestVerbs[ps.conquestChoice] + " " + target + " when conquered");
        if (ok) {
            ps.conquestDirty = false;
            if (kept && ps.conquestChoice != edits::kConquestAnnex)
                SendModValue(ps, edits::kModValConquestChoice, ps.conquestChoice, "Kept conquest preset");
        }
    }
    w::FormRow("Keep enforced", "Writes the chosen outcome (colonize or liberate) for every conquered country each day. "
                                "Annex is the game's default and needs no lock.");
    bool keep = kept;
    ImGui::BeginDisabled(!gLock.ok || (!kept && ps.conquestChoice == edits::kConquestAnnex));
    if (w::Toggle("Restore every day##conquest_keep", &keep)) {
        if (keep) {
            if (SendModValue(ps, edits::kModValConquestChoice, ps.conquestChoice, "Kept conquest preset"))
                SendModFlag(ps, mods::kModAiColonize, true, "Daily conquest preset");
        } else {
            SendModFlag(ps, mods::kModAiColonize, false, "Daily conquest preset");
        }
    }
    ImGui::EndDisabled();
    DisabledTip(gLock);

    char status[64];
    std::snprintf(status, sizeof(status), "On for %d of %d countries", aiOn, aiTotal);
    w::FormRow("AI Colonizes", "Host only. Every country run by the computer colonizes instead of annexing, restored each day. "
                               "Countries played by people keep their own presets.");
    w::Muted(status);
    w::FormAction();
    if (aiOn > 0) {
        if (ConfirmButton("Turn off", w::FormActionW(), w::ButtonKind::Secondary, gAll, true, "Stop AI colonizing?",
                          "Every country stops restoring its conquest preset each day, including countries set on this page.", "Turn off")) {
            std::string why;
            Report(edits::SetRegionMods(0, 0, mods::kModAiColonize, &why), why, "AI colonizing turned off");
        }
    } else {
        if (ConfirmButton("Turn on", w::FormActionW(), w::ButtonKind::Primary, gAll, aiTotal > 0, "AI colonizes instead of annexing?",
                          "Every country run by the computer colonizes the countries it conquers instead of annexing them.", "Turn on")) {
            std::string why, lastWhy;
            bool ok = edits::SetRegionMods(0, mods::kModAiColonize, 0, &why);
            lastWhy = why;
            for (int h : ps.humans)
                if (ok) {
                    ok = edits::SetRegionMods(h, 0, mods::kModAiColonize, &why);
                    if (!ok) lastWhy = why;
                }
            Report(ok, lastWhy, "AI countries now colonize instead of annexing");
        }
    }
    w::EndForm();
    w::VSpace(w::GapSm());
    w::Caption("Presets apply in multiplayer and whenever this country is the conqueror. In single player the computer's own "
               "conquests still annex.");
    w::EndCard();
}

// ------------------------------------------------------------------ identity (G11-G14)
void DrawIdentity(PageState& ps) {
    const std::string country = Name(ps.region);
    const Gate gName = CanEdit(sigs::Ok("region_set_name"), edits::kCatGovernment, edits::Rule::Own, ps.region);
    const Gate gFlag = CanEdit(sigs::Ok("off_flagnum"), edits::kCatGovernment, edits::Rule::Own, ps.region);
    const Gate gColor = CanEdit(sigs::Ok("off_region_color"), edits::kCatGovernment, edits::Rule::Own, ps.region);
    const Gate gDecide = CanEdit(sigs::Ok("region_decision_exec"), edits::kCatGovernment, edits::Rule::Own, ps.region);

    // The identity decision is issued at the capital hex (CVP capitalx / capitaly).
    int cx = -1, cy = -1;
    if (const uintptr_t rec = game::RegionPtr(ps.region)) {
        double x = 0, y = 0;
        const game::Field* fx = game::FindField("CVP", "capitalx");
        const game::Field* fy = game::FindField("CVP", "capitaly");
        if (fx && fy && game::ReadField(rec, *fx, 0, x) && game::ReadField(rec, *fy, 0, y)) {
            cx = static_cast<int>(x);
            cy = static_cast<int>(y);
        }
    }
    const bool hasCapital = cx >= 0 && cy >= 0;

    w::BeginCard("##gov_identity");
    w::CardHeader("Identity", HintIfFits("Identity", "name, flag and map colour", 0.0f));
    w::BeginForm("##identity_form", ActW());

    w::FormRow("Name", "1 to 63 characters, letters, digits and punctuation.");
    ImGui::BeginDisabled(!gName.ok);
    if (ImGui::InputTextWithHint("##name", "Country name", ps.name, sizeof(ps.name))) ps.nameDirty = ps.gov.displayName != ps.name;
    ImGui::EndDisabled();
    DisabledTip(gName);
    w::FormAction();
    if (GatedButton("Rename", ps.nameDirty ? w::ButtonKind::Primary : w::ButtonKind::Secondary, w::FormActionW(), gName,
                    ps.nameDirty && ps.name[0] != '\0')) {
        std::string why;
        const std::string newName = ps.name;
        const bool ok = edits::RenameRegion(ps.region, newName, &why);
        Report(ok, why, country + " renamed to " + newName);
        if (ok) ps.nameDirty = false;
    }

    w::FormRow("Flag", "Only flags that a country already uses are offered, so the image is loaded.");
    ImGui::BeginDisabled(!gFlag.ok);
    if (ValueCombo("##flag", &ps.flagPick, ps.flags, ps.flagNames, "No flag")) ps.flagDirty = ps.flagPick != ps.gov.flag;
    ImGui::EndDisabled();
    DisabledTip(gFlag);
    w::FormAction();
    if (ApplyButton("flag", ps.flagDirty, gFlag)) {
        std::string why;
        const bool ok = edits::SetFlag(ps.region, ps.flagPick, &why);
        Report(ok, why, "Flag of " + country + " changed to flag " + std::to_string(ps.flagPick));
        if (ok) ps.flagDirty = false;
    }

    w::FormRow("Map colour", "Hex RGB, for example 3A7BD5. The map shows the new colour after the next map mode switch.");
    {
        const float valueW = ImGui::CalcItemWidth();
        const float sw = w::ControlH();
        ImGui::BeginDisabled(!gColor.ok);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, w::Radius());
        if (ImGui::ColorButton("##swatch", ImVec4(ps.color[0], ps.color[1], ps.color[2], 1.0f),
                               ImGuiColorEditFlags_NoAlpha | ImGuiColorEditFlags_NoTooltip, ImVec2(sw, sw)))
            ImGui::OpenPopup("##colorpick");
        ImGui::PopStyleVar();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Pick a colour");
        if (ImGui::BeginPopup("##colorpick")) {
            ImGui::SetNextItemWidth(w::Px(200));
            if (ImGui::ColorPicker3("##picker", ps.color, ImGuiColorEditFlags_NoSidePreview | ImGuiColorEditFlags_NoInputs)) {
                ColorToHex(ps);
                ps.colorDirty = (ArgbOf(ps.color) & 0xFFFFFFu) != (ps.gov.color & 0xFFFFFFu);
            }
            ImGui::EndPopup();
        }
        w::SameRow();
        ImGui::SetNextItemWidth(std::max(w::Px(64), valueW - sw - w::GapSm()));
        if (ImGui::InputTextWithHint("##hex", "RRGGBB", ps.colorHex, sizeof(ps.colorHex),
                                     ImGuiInputTextFlags_CharsHexadecimal | ImGuiInputTextFlags_CharsUppercase) &&
            HexToColor(ps.colorHex, ps.color))
            ps.colorDirty = (ArgbOf(ps.color) & 0xFFFFFFu) != (ps.gov.color & 0xFFFFFFu);
        ImGui::EndDisabled();
        DisabledTip(gColor);
    }
    w::FormAction();
    if (ApplyButton("color", ps.colorDirty && std::strlen(ps.colorHex) == 6, gColor)) {
        std::string why;
        const uint32_t argb = ArgbOf(ps.color);
        const bool ok = edits::SetColor(ps.region, argb, &why);
        Report(ok, why, "Map colour of " + country + " changed to " + ColorText(argb));
        if (ok) ps.colorDirty = false;
    }

    const char* decisionHelp = "Experimental. The game's own identity decision, issued at the capital. Other decisions are not offered.";
    w::FormRow("Adopt identity of", decisionHelp);
    ImGui::BeginDisabled(!gDecide.ok || !hasCapital);
    if (gp::RegionCombo("##identity_target", &ps.identityTarget, 0.0f, "Choose a country") && ps.identityTarget == ps.region)
        ps.identityTarget = 0;
    ImGui::EndDisabled();
    DisabledTip(gDecide);
    w::FormAction();
    if (ConfirmButton("Adopt", w::FormActionW(), w::ButtonKind::Primary, gDecide, hasCapital && ps.identityTarget > 0,
                      "Adopt another identity?",
                      country + " adopts the identity of " + Name(ps.identityTarget) + ". This is experimental.", "Adopt")) {
        std::string why;
        Report(edits::RegionDecision(ps.region, cx, cy, 0, edits::kDecisionAdoptIdentity, ps.identityTarget, &why), why,
               country + " adopted the identity of " + Name(ps.identityTarget));
    }
    w::FormRow("Revert identity", decisionHelp);
    w::Muted(hasCapital ? "Back to its original identity" : "No capital to issue the decision at");
    w::FormAction();
    if (ConfirmButton("Revert", w::FormActionW(), w::ButtonKind::Secondary, gDecide, hasCapital, "Revert the identity?",
                      country + " returns to its original identity. This is experimental.", "Revert")) {
        std::string why;
        Report(edits::RegionDecision(ps.region, cx, cy, 0, edits::kDecisionRevertIdentity, 0, &why), why,
               country + " reverted its identity");
    }
    w::EndForm();
    w::EndCard();
}

// ------------------------------------------------------------------ page
void DrawGovernment() {
    PageState& ps = St();
    Refresh(ps, false);
    if (ps.region <= 0 || !ps.gov.valid) {
        w::EmptyState("No country", "Countries appear once a scenario has finished loading.");
        return;
    }
    DrawCountry(ps);
    w::CardGap();
    DrawCabinet(ps);
    w::CardGap();
    DrawGovType(ps);
    w::CardGap();
    DrawElections(ps);
    w::CardGap();
    DrawAiBehaviour(ps);
    w::CardGap();
    DrawPosture(ps);
    w::CardGap();
    DrawConquest(ps);
    w::CardGap();
    DrawIdentity(ps);
}

bool GovernmentAvailable() { return game::InGame() && game::Caps().read; }

} // namespace

void RegisterGovernmentPage() {
    RegisterPage(Page{"government", "Government", "Nation", "Leader, cabinet, AI behaviour and identity", &DrawGovernment,
                      &GovernmentAvailable});
}

} // namespace sc::ui
