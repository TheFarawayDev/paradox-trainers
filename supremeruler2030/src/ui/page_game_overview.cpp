// Nation > Overview: version, clock and speed, the player's nation at a glance, the persistent modifiers
// that apply to it (FEATURES_SPEC 2.10 O1, each a link to the page that controls it), a few confirmed
// quick actions and, in multiplayer, the game's own peer table.
//
// This file also defines the small helper set shared by every Game page (namespace sc::ui::gp):
// a cached list of active regions, a searchable region picker, the multiplayer note, edit-result
// toasts and a non-destructive confirmation button. The other page_game_*.cpp files declare the
// same prototypes at their top (no shared header, to keep the module to its own files). Signatures
// are frozen; the internals are drawn with the w:: kit.
#include "ui/ui.h"
#include "core/core.h"
#include "game/game.h"
#include "game/edits.h"
#include "game/mods.h"
#include "net/sync.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <string_view>
#include <vector>

namespace sc::ui::detail {
void Navigate(const char* pageId);   // ui.cpp
}

// ------------------------------------------------------------------ shared Game-page helpers
namespace sc::ui::gp {

struct RegionRow {
    int         index = 0;
    uint16_t    cvp = 0;
    std::string name;
};

namespace {
struct RegionCache {
    double                   at = -1.0;
    int                      frame = -1;      // ImGui frame of the last staleness check
    int                      maxIndex = -1;
    std::vector<RegionRow>   rows;    // sorted by name
    std::vector<std::string> names;   // by runtime index (empty = inactive)
};
RegionCache& Cache() {
    static RegionCache c;
    return c;
}
const std::string& Dash() {
    static const std::string d = "-";
    return d;
}
char g_comboFilter[96] = {};
} // namespace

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

// The cache is rebuilt at most once per ImGui frame, and only by the first call of that frame. So every
// reference handed out by Regions()/RegionNameCached() stays valid until the end of the frame (pages hold
// several names at once, and sort comparators call RegionNameCached twice per comparison).
const std::vector<RegionRow>& Regions() {
    RegionCache& c = Cache();
    const int frame = ImGui::GetCurrentContext() ? ImGui::GetFrameCount() : -2;
    if (c.at >= 0.0 && frame == c.frame) return c.rows;
    c.frame = frame;
    const double now = NowSeconds();
    const int maxIdx = game::RegionMaxIndex();
    if (c.at >= 0.0 && now - c.at < 1.0 && maxIdx == c.maxIndex) return c.rows;
    c.at = now;
    c.maxIndex = maxIdx;
    c.rows.clear();
    c.names.assign(static_cast<size_t>(std::clamp(maxIdx, 0, 0x3FF) + 1), std::string());
    for (int i = 1; i <= maxIdx && i <= 0x3FF; ++i) {
        if (!game::RegionActive(i)) continue;
        RegionRow r;
        r.index = i;
        r.cvp = game::RegionCvpId(i);
        r.name = game::RegionName(i);
        if (r.name.empty()) r.name = "Region " + std::to_string(r.cvp);
        c.names[static_cast<size_t>(i)] = r.name;
        c.rows.push_back(std::move(r));
    }
    std::sort(c.rows.begin(), c.rows.end(), [](const RegionRow& a, const RegionRow& b) {
        const int cmp = _stricmp(a.name.c_str(), b.name.c_str());
        return cmp != 0 ? cmp < 0 : a.index < b.index;
    });
    return c.rows;
}

const std::string& RegionNameCached(int index) {
    Regions();
    const RegionCache& c = Cache();
    if (index <= 0 || static_cast<size_t>(index) >= c.names.size() || c.names[static_cast<size_t>(index)].empty()) return Dash();
    return c.names[static_cast<size_t>(index)];
}

// Searchable region combo in the kit style. With noneLabel set, index 0 is selectable and shown as that
// label. width > 0 (or < 0, ImGui semantics) sets the width; 0 keeps a width set by the caller (form row)
// or fills the available width.
bool RegionCombo(const char* id, int* region, float width, const char* noneLabel) {
    const int player = game::PlayerRegion();
    std::string preview = (*region == 0 && noneLabel) ? std::string(noneLabel) : RegionNameCached(*region);
    if (*region != 0 && *region == player) preview += " (you)";
    bool changed = false;
    if (width != 0.0f) ImGui::SetNextItemWidth(width);
    else if (!(GImGui->NextItemData.HasFlags & ImGuiNextItemDataFlags_HasWidth)) ImGui::SetNextItemWidth(-FLT_MIN);
    const float popupW = std::max(ImGui::CalcItemWidth(), w::Px(240));
    ImGui::SetNextWindowSizeConstraints(ImVec2(popupW, 0), ImVec2(FLT_MAX, FLT_MAX));
    if (w::BeginCombo(id, preview.c_str(), ImGuiComboFlags_HeightLargest)) {
        if (ImGui::IsWindowAppearing()) {
            g_comboFilter[0] = '\0';
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(-FLT_MIN);
        w::SearchBox("##regionsearch", g_comboFilter, sizeof(g_comboFilter), "Search countries");
        w::VSpace(w::Px(w::tok::kSpace1));
        const std::vector<RegionRow>& rows = Regions();
        if (ImGui::BeginChild("##regionlist", ImVec2(0, w::Px(280)), ImGuiChildFlags_None)) {
            if (noneLabel && g_comboFilter[0] == '\0') {
                if (w::ComboItem(noneLabel, *region == 0)) {
                    if (*region != 0) changed = true;
                    *region = 0;
                    ImGui::CloseCurrentPopup();
                }
            }
            int shown = 0;
            for (const RegionRow& r : rows) {
                if (!ContainsNoCase(r.name, g_comboFilter)) continue;
                ++shown;
                ImGui::PushID(r.index);
                const std::string label = r.index == player ? r.name + " (you)" : r.name;
                const bool sel = *region == r.index;
                if (w::ComboItem(label.c_str(), sel)) {
                    if (!sel) changed = true;
                    *region = r.index;
                    ImGui::CloseCurrentPopup();
                }
                if (sel && ImGui::IsWindowAppearing()) ImGui::SetScrollHereY();
                ImGui::PopID();
            }
            if (shown == 0) w::Muted("No country matches.");
        }
        ImGui::EndChild();
        w::EndCombo();
    }
    return changed;
}

void MultiplayerNote() {
    if (!game::IsMultiplayer()) return;
    w::Caption("Multiplayer: every edit is applied on all players' games at the same game minute, so values update a "
               "moment after you apply them.");
}

void ReportEdit(bool ok, const std::string& why, const std::string& what) {
    if (ok) {
        if (game::IsMultiplayer()) Toast(ToastKind::Success, "%s (applies on every PC at the next game minute)", what.c_str());
        else Toast(ToastKind::Success, "%s", what.c_str());
    } else {
        Toast(ToastKind::Error, "%s refused: %s", what.c_str(), why.empty() ? "the edit could not be queued" : why.c_str());
    }
}

// Like w::DangerButton but for non-destructive actions (accent confirm). danger=true forwards to it.
bool ConfirmButton(const char* label, const char* body, bool danger) {
    if (danger) return w::DangerButton(label, body);
    ImGui::PushID(label);
    if (w::SecondaryButton(label)) ImGui::OpenPopup("##confirm");
    bool confirmed = false;
    const std::string title(label, ImGui::FindRenderedTextEnd(label));
    if (w::BeginDialog("##confirm", title.c_str())) {
        w::DialogText(body ? body : "Apply this change?");
        if (w::DialogActions("Apply") == w::DialogResult::Confirm) confirmed = true;
        w::EndDialog();
    }
    ImGui::PopID();
    return confirmed;
}

// Stable, readable colour per region index (muted on the dark theme); used by the minimap and chips.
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

void TextRight(const char* text, ImVec4 color) {
    const float wdt = ImGui::CalcTextSize(text).x;
    const float avail = ImGui::GetContentRegionAvail().x;
    if (avail > wdt) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - wdt);
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
}

// Legacy title row (kept for pages not yet moved to w::BeginCardHeader): TitleRow + extras on the same
// line + EndTitleRow. Now the kit's card header, so spacing matches every other card.
void TitleRow(const char* text, const char* hint) { w::BeginCardHeader(text, hint); }
void EndTitleRow() { w::EndCardHeader(); }

void MutedWrapped(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, theme::TextMuted());
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

// Small amber "Experimental" pill + (?) explaining why a feature rests on medium-confidence RE.
void ExperimentalBadge(const char* why) {
    w::Badge("Experimental", theme::Warn());
    ImGui::SameLine(0.0f, w::Px(w::tok::kSpace1));
    w::Help(why);
}

ImVec4 ApprovalColor(double v01) {
    if (v01 >= 0.6) return theme::Good();
    if (v01 >= 0.4) return theme::Warn();
    return theme::Bad();
}

std::string Percent(double v01, int decimals) { return w::Percent(v01, decimals); }

} // namespace sc::ui::gp

// ------------------------------------------------------------------ Overview page
namespace sc::ui {
void RegisterOverviewPage();

namespace {

const char* MonthName(int m) {
    static const char* kM[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    return (m >= 1 && m <= 12) ? kM[m - 1] : "?";
}

std::string FormatBuildTime(uint32_t ts) {
    if (ts == 0) return "unknown";
    const std::time_t t = static_cast<std::time_t>(ts);
    std::tm tmv{};
    if (gmtime_s(&tmv, &t) != 0) return "unknown";
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d", &tmv);
    return buf;
}

const char* DefconText(int d) {
    switch (d) {
    case 1: return "maximum readiness";
    case 2: return "high readiness";
    case 3: return "increased readiness";
    case 4: return "raised readiness";
    case 5: return "peacetime";
    default: return "not set";
    }
}

// Snapshot refreshed a few times per second so the page does not hit game memory every frame.
struct Snapshot {
    double              at = -1.0;
    game::Version       ver;
    game::Date          date{};
    int32_t             day = 0;
    uint32_t            slice = 0, delay = 0;
    bool                paused = false;
    int                 speed = 0;
    bool                mp = false, host = false;
    int                 localSlot = 0;
    uint64_t            lobby = 0, hostId = 0;
    std::vector<game::NetPeer> peers;
    int                 player = 0;
    game::RegionSummary sum;
};

Snapshot& Snap() {
    static Snapshot s;
    return s;
}

void Refresh(Snapshot& s) {
    const double now = NowSeconds();
    if (s.at >= 0.0 && now - s.at < 0.25) return;
    s.at = now;
    s.ver = game::GameVersion();
    s.date = game::CurrentDate();
    s.day = game::DayNumber();
    s.slice = game::Slice();
    s.delay = game::CommandDelay();
    s.paused = game::Paused();
    s.speed = game::SpeedLevel();
    s.mp = game::IsMultiplayer();
    s.host = game::IsHost();
    s.localSlot = game::LocalSlot();
    s.lobby = s.mp ? game::LobbyId() : 0;
    s.hostId = s.mp ? game::HostSteamId() : 0;
    s.peers = s.mp ? game::NetPeers() : std::vector<game::NetPeer>{};
    s.player = game::PlayerRegion();
    s.sum = s.player > 0 ? game::Summary(s.player) : game::RegionSummary{};
}

// Units are counted at most every 2 s (walks the whole unit list under its lock).
int OwnedUnits(int player) {
    static double at = -1.0;
    static int cached = -1, cachedFor = -1;
    if (!game::Caps().units || player <= 0) return -1;
    const double now = NowSeconds();
    if (cachedFor == player && at >= 0.0 && now - at < 2.0) return cached;
    at = now;
    cachedFor = player;
    int n = 0;
    game::ForEachUnit([&](const game::UnitInfo& u) {
        if (u.owner == player) ++n;
        return true;
    });
    cached = n;
    return n;
}

// Tooltip on the last item, also when it is disabled.
void DisabledTip(bool disabled, const std::string& why) {
    if (disabled && !why.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", why.c_str());
}

// ---------------------------------------------------------------- session card
void DrawSession(Snapshot& s) {
    w::BeginCard("##ov_session");
    const int cols = ImGui::GetContentRegionAvail().x >= w::Px(640) ? 4 : 2;
    if (w::BeginColumns("##ov_sessionstats", cols)) {
        char v[96], sub[160];
        const mem::Module& m = mem::Game();
        const bool known = s.ver.major == 12 && s.ver.minor == 1 && (s.ver.build == 1376 || s.ver.build == 1378);
        w::NextColumn();
        std::snprintf(v, sizeof(v), "%d.%d.%d", s.ver.major, s.ver.minor, s.ver.build);
        std::snprintf(sub, sizeof(sub), "exe built %s", FormatBuildTime(m.timestamp).c_str());
        w::Stat("Game version", v, known ? sub : "untested build, check Offsets", known ? ImVec4(0, 0, 0, 0) : theme::Warn());
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Paradox was checked against 12.1.1376 and 12.1.1378.\nPE timestamp 0x%08X", m.timestamp);

        w::NextColumn();
        if (s.date.year > 0) std::snprintf(v, sizeof(v), "%d %s %d", s.date.day, MonthName(s.date.month), s.date.year);
        else std::snprintf(v, sizeof(v), "-");
        std::snprintf(sub, sizeof(sub), "%02d:%02d, day %d", s.date.hour, s.date.minute, s.day);
        w::Stat("Game date", v, sub);

        w::NextColumn();
        if (s.paused) std::snprintf(v, sizeof(v), "Paused");
        else std::snprintf(v, sizeof(v), "Speed %d", s.speed);
        std::snprintf(sub, sizeof(sub), "minute %s, delay %u", w::Number(static_cast<double>(s.slice)).c_str(), s.delay);
        w::Stat("Simulation", v, sub, s.paused ? theme::Warn() : ImVec4(0, 0, 0, 0));
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("A game minute (slice) is identical on every PC.\nCommand delay = game minutes between issuing an order and running it.");

        w::NextColumn();
        if (!s.mp) {
            w::Stat("Session", "Single player", "edits apply immediately");
        } else {
            int connected = 0;
            for (const game::NetPeer& p : s.peers) connected += p.state == 2 ? 1 : 0;
            std::snprintf(sub, sizeof(sub), "%d player%s, slot %d", connected, connected == 1 ? "" : "s", s.localSlot);
            w::Stat("Multiplayer", s.host ? "Hosting" : "Client", sub, theme::Info());
        }
        w::EndColumns();
    }

    w::VSpace(w::Gap());
    const bool canSpeed = sigs::Ok("request_game_speed") && sigs::Ok("ui_mode");
    w::BeginForm("##ov_speedform");
    w::FormRow("Game speed", "Uses the game's own speed request. In multiplayer a pause is lockstepped (every player pauses "
                             "at the same game minute); speed changes follow the game's own rules.");
    static const char* const kSpeeds[] = {"Pause", "1", "2", "3", "4", "5", "6"};
    int cur = s.paused ? 0 : std::clamp(s.speed, 0, 6);
    ImGui::SetNextItemWidth(std::min(ImGui::CalcItemWidth(), w::ButtonW("Pause") * 7.0f));
    ImGui::BeginDisabled(!canSpeed);
    if (w::Segmented("##speed", &cur, kSpeeds, 7)) {
        game::RequestSpeed(cur);
        s.at = -1.0;
    }
    ImGui::EndDisabled();
    DisabledTip(!canSpeed, "Speed control is unavailable: the request_game_speed signature did not resolve");
    w::EndForm();
    w::EndCard();
}

// ---------------------------------------------------------------- nation card
void DrawNation(Snapshot& s) {
    w::BeginCard("##ov_nation");
    if (s.player <= 0 || !game::RegionActive(s.player)) {
        w::CardHeader("Your nation");
        w::EmptyState("No player country", "The game has not assigned you a country yet. This fills in once you are playing one.");
        w::EndCard();
        return;
    }
    const std::string& name = gp::RegionNameCached(s.player);
    char hint[64];
    std::snprintf(hint, sizeof(hint), "CVP %u, index %d", static_cast<unsigned>(game::RegionCvpId(s.player)), s.player);
    w::BeginCardHeader(name.c_str(), hint);
    w::Badge("Your country", theme::Accent());
    const int master = game::RegionMaster(s.player);
    if (master > 0) {
        w::SameRow();
        const std::string t = "Puppet of " + gp::RegionNameCached(master);
        w::Badge(t.c_str(), theme::Warn());
    }
    w::EndCardHeader();

    const game::RegionSummary& r = s.sum;
    const int cols = ImGui::GetContentRegionAvail().x >= w::Px(720) ? 6 : 3;
    if (w::BeginColumns("##ov_nationstats", cols)) {
        char v[64], sub[96];
        w::NextColumn();
        w::Stat("Treasury", w::Money(r.treasury).c_str(), r.treasury < 0 ? "in debt" : "available funds",
                r.treasury < 0 ? theme::Bad() : ImVec4(0, 0, 0, 0));
        w::NextColumn();
        std::snprintf(sub, sizeof(sub), "%s per capita", w::Money(r.gdpc).c_str());
        w::Stat("GDP", w::Money(r.gdp).c_str(), sub);
        w::NextColumn();
        w::Stat("Civilian approval", w::Percent(r.civApproval).c_str(),
                r.civApproval >= 0.6f ? "content" : r.civApproval >= 0.4f ? "uneasy" : "unrest", gp::ApprovalColor(r.civApproval));
        w::NextColumn();
        w::Stat("Military approval", w::Percent(r.milApproval).c_str(),
                r.milApproval >= 0.6f ? "loyal" : r.milApproval >= 0.4f ? "wavering" : "disloyal", gp::ApprovalColor(r.milApproval));
        w::NextColumn();
        std::snprintf(v, sizeof(v), "%d", r.defcon);
        w::Stat("DEFCON", v, DefconText(r.defcon), r.defcon > 0 && r.defcon <= 2 ? theme::Warn() : ImVec4(0, 0, 0, 0));
        w::NextColumn();
        const int units = OwnedUnits(s.player);
        if (units >= 0) std::snprintf(sub, sizeof(sub), "%s units in service", w::Number(units).c_str());
        else if (r.population > 0) std::snprintf(sub, sizeof(sub), "%s people", w::Number(r.population).c_str());
        else sub[0] = '\0';
        w::Stat("Tech level", w::Fixed(r.techLevel, 1).c_str(), sub);
        w::EndColumns();
    }

    w::VSpace(w::Gap());
    w::Divider();
    w::VSpace(w::Gap());
    w::CardHeader("Quick actions", "each asks for confirmation");

    const int p = s.player;
    std::string why;
    char body[256];
    // Buttons flow onto a new row when the next one would not fit.
    float rowLeft = ImGui::GetContentRegionAvail().x;
    auto next = [&](const char* label) {
        const float bw = w::ButtonW(label);
        if (rowLeft >= w::GapSm() + bw) {
            w::SameRow();
            rowLeft -= w::GapSm() + bw;
        } else {
            w::VSpace(w::GapSm());
            rowLeft = ImGui::GetContentRegionAvail().x - bw;
        }
    };
    rowLeft -= w::ButtonW("Add $10B");

    // Treasury
    std::string deny;
    const bool hasTreasury = game::FindField("CVP", "treasury") != nullptr;
    const bool okCountry = edits::Allowed(edits::kCatCountries, edits::Rule::Own, p, &deny);
    bool off = !hasTreasury || !okCountry;
    ImGui::BeginDisabled(off);
    std::snprintf(body, sizeof(body), "Add $10.00B to %s's treasury (now %s).", name.c_str(), w::Money(r.treasury).c_str());
    if (gp::ConfirmButton("Add $10B", body, false)) {
        const double target = game::Summary(p).treasury + 10e9;
        const bool ok = edits::SetRegionField(p, "treasury", 0, target, &why);
        gp::ReportEdit(ok, why, "Treasury of " + name + " set to " + w::Money(target));
    }
    ImGui::EndDisabled();
    DisabledTip(off, hasTreasury ? deny : "The treasury field was not found in the field tables");

    next("Max approval");
    const bool hasApproval = game::FindField("CVP", "civapproval") && game::FindField("CVP", "milapproval");
    off = !hasApproval || !okCountry;
    ImGui::BeginDisabled(off);
    if (gp::ConfirmButton("Max approval", "Set civilian and military approval to 100%.", false)) {
        bool ok = edits::SetRegionField(p, "civapproval", 0, 1.0, &why);
        if (ok) ok = edits::SetRegionField(p, "milapproval", 0, 1.0, &why);
        gp::ReportEdit(ok, why, "Approval of " + name + " set to 100%");
    }
    ImGui::EndDisabled();
    DisabledTip(off, hasApproval ? deny : "The approval fields were not found in the field tables");

    next("Refill all units");
    std::string denyMil;
    const bool unitsOk = game::Caps().units && game::Caps().actions;
    off = !unitsOk || !edits::Allowed(edits::kCatMilitary, edits::Rule::Own, p, &denyMil);
    ImGui::BeginDisabled(off);
    if (gp::ConfirmButton("Refill all units", "Restore strength, fuel, supply, morale and efficiency of every unit you own.", false)) {
        const bool ok = edits::RefillUnits(p, &why);
        gp::ReportEdit(ok, why, "All units of " + name + " refilled");
    }
    ImGui::EndDisabled();
    DisabledTip(off, unitsOk ? denyMil : "Unit signatures did not resolve");

    next("Complete all tech");
    // act::CompleteAllTech needs sim_lock (Caps().actions) and the game allocator (game_new) for lazily
    // allocated known-bitsets; without game_new it would be refused on the sim thread after "queued".
    std::string denyTech;
    const bool techOk = game::Caps().tech && game::Caps().actions && sigs::Ok("game_new");
    off = !techOk || !edits::Allowed(edits::kCatTechnology, edits::Rule::Own, p, &denyTech);
    ImGui::BeginDisabled(off);
    if (gp::ConfirmButton("Complete all tech",
                          "Mark every technology as researched for your country. This cannot be undone from Paradox.", true)) {
        const bool ok = edits::CompleteAllTech(p, &why);
        gp::ReportEdit(ok, why, "All technologies completed for " + name);
    }
    ImGui::EndDisabled();
    DisabledTip(off, techOk ? denyTech : "Technology signatures did not resolve (tech_table, sim_lock or game_new)");

    if (!game::Caps().lockstep && s.mp) {
        w::VSpace(w::GapSm());
        w::Badge("Lockstep unavailable", theme::Bad());
        w::SameRow();
        w::Muted("Edits cannot be synchronised in this multiplayer game, so they are refused.");
    } else if (s.mp) {
        w::VSpace(w::GapSm());
        gp::MultiplayerNote();
    }
    w::EndCard();
}

// ---------------------------------------------------------------- active modifiers (O1)
struct Chip {
    std::string text;
    const char* page;      // page id that controls it
    const char* pageName;  // for the tooltip
    bool        global;    // game-wide rather than your nation
};

const char* PageForBit(int bit, const char** pageName) {
    switch (1u << bit) {
    case mods::kModTreasuryFloor:
    case mods::kModFreezeApproval:
        *pageName = "Countries";
        return "countries";
    case mods::kModLockStance:
    case mods::kModLockInitiative:
    case mods::kModAiColonize:
        *pageName = "Government";
        return "government";
    case mods::kModWarProtected:
        *pageName = "Diplomacy";
        return "diplomacy";
    default:
        *pageName = "Military";
        return "military";
    }
}

std::string BitChipText(int bit, const mods::RegionMods& m) {
    const uint32_t b = 1u << bit;
    if (b == mods::kModTreasuryFloor) return "Treasury floor " + w::Money(m.treasuryFloor);
    if (b == mods::kModFreezeApproval)
        return "Approval held at " + w::Percent(m.civApproval) + " and " + w::Percent(m.milApproval);
    return mods::RegionModName(bit);
}

// Cached per ModState revision and player, so the chip list is not rebuilt every frame.
const std::vector<Chip>& ActiveChips(int player) {
    static std::vector<Chip> chips;
    static uint32_t rev = 0xFFFFFFFFu;
    static int forPlayer = -1;
    static double at = -1.0;
    const double now = NowSeconds();
    const uint32_t r = mods::Revision();
    if (r == rev && forPlayer == player && at >= 0.0 && now - at < 1.0) return chips;
    rev = r;
    forPlayer = player;
    at = now;
    chips.clear();
    const mods::ModState st = mods::Snapshot();
    const uint16_t cvp = player > 0 ? game::RegionCvpId(player) : 0;
    auto other = [](uint16_t c) { return gp::RegionNameCached(game::RegionIndexFromCvp(c)); };
    if (const mods::RegionMods* m = mods::FindRegion(st, cvp)) {
        for (int bit = 0; bit < mods::kRegionModCount; ++bit) {
            if (!(m->flags & (1u << bit))) continue;
            Chip c;
            c.text = BitChipText(bit, *m);
            c.page = PageForBit(bit, &c.pageName);
            c.global = false;
            chips.push_back(std::move(c));
        }
    }
    for (const mods::WarProtectPair& pr : st.warProtectPairs) {
        if (pr.a != cvp && pr.b != cvp) continue;
        chips.push_back({"No war with " + other(pr.a == cvp ? pr.b : pr.a), "diplomacy", "Diplomacy", false});
    }
    for (const mods::RelationLock& l : st.relationLocks) {
        if (l.a != cvp) continue;
        chips.push_back({"Relation with " + other(l.b) + " locked", "diplomacy", "Diplomacy", false});
    }
    for (const mods::ResearchLock& l : st.researchLocks) {
        if (l.cvp != cvp) continue;
        const std::string what = l.kind == edits::kResearchLockTech ? game::TechName(l.id) : game::DesignName(l.id);
        chips.push_back({"Locked: " + (what.empty() ? "#" + std::to_string(l.id) : what), "tech", "Technology", false});
    }
    // Game-wide
    if (st.global.minHexSupply > 0)
        chips.push_back({"Minimum hex supply " + std::to_string(st.global.minHexSupply), "map", "Map", true});
    int cheatsOn = 0;
    for (int wd = 0; wd < mods::kCheatWords; ++wd) {
        uint32_t on = st.global.ownedMask[wd] & st.global.value[wd];
        while (on) {
            cheatsOn += 1;
            on &= on - 1;
        }
    }
    if (cheatsOn > 0)
        chips.push_back({std::to_string(cheatsOn) + (cheatsOn == 1 ? " cheat on" : " cheats on"), "cheats", "Cheats", true});
    if (st.global.worldPeace.active) chips.push_back({"World peace in progress", "diplomacy", "Diplomacy", true});
    if (st.global.massWar.active) chips.push_back({"Mass war in progress", "diplomacy", "Diplomacy", true});
    return chips;
}

// One chip = a kit badge that links to the page controlling it. Wraps to new rows like text.
void ChipFlow(const std::vector<Chip>& chips, bool global) {
    ImFont* small = theme::F().small ? theme::F().small : ImGui::GetFont();
    const float padX = w::Px(w::tok::kSpace2);
    const float avail = ImGui::GetContentRegionAvail().x;
    float x = 0.0f;
    bool first = true;
    for (size_t i = 0; i < chips.size(); ++i) {
        const Chip& c = chips[i];
        if (c.global != global) continue;
        ImGui::PushFont(small);
        const float cw = std::round(ImGui::CalcTextSize(c.text.c_str()).x + padX * 2.0f);
        ImGui::PopFont();
        if (!first && x + w::GapSm() + cw <= avail) {
            w::SameRow();
            x += w::GapSm() + cw;
        } else {
            if (!first) w::VSpace(w::GapSm());
            x = cw;
        }
        first = false;
        ImGui::PushID(static_cast<int>(i));
        w::Badge(c.text.c_str(), global ? theme::Info() : theme::Accent());
        ImGui::PopID();
        if (ImGui::IsItemHovered()) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            ImGui::SetTooltip("Set on the %s page. Click to open it.", c.pageName);
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) detail::Navigate(c.page);
        }
    }
}

void DrawModifiers(const Snapshot& s) {
    w::BeginCard("##ov_mods");
    const std::vector<Chip>& chips = ActiveChips(s.player);
    int mine = 0, global = 0;
    for (const Chip& c : chips) (c.global ? global : mine) += 1;
    w::BeginCardHeader("Active modifiers", "kept in sync on every PC");
    w::CardHeaderRight();
    w::Help("Persistent modifiers are part of Paradox's replicated state. Every PC enforces them at the same game minute, "
            "the host re-sends them after every load and when a player joins, and the watchdog compares them. "
            "Click a modifier to open the page that controls it.");
    w::EndCardHeader();
    if (mine == 0) {
        w::Muted("Your nation has no persistent modifiers.");
    } else {
        ChipFlow(chips, false);
    }
    if (global > 0) {
        w::VSpace(w::Gap());
        w::Muted("Game-wide");
        w::VSpace(w::GapSm());
        ChipFlow(chips, true);
    }
    w::EndCard();
}

// ---------------------------------------------------------------- multiplayer peers (game's table)
void DrawPeers(const Snapshot& s) {
    if (!s.mp) return;
    w::BeginCard("##ov_mp");
    w::BeginCardHeader("Multiplayer session", s.host ? "you are the game host" : "connected to a host");
    w::CardHeaderRight();
    if (w::SecondaryButton("Open sync")) detail::Navigate("multiplayer");
    w::EndCardHeader();

    const char* role = "not linked";
    switch (sync::CurrentRole()) {
    case sync::Role::Host: role = "host"; break;
    case sync::Role::Client: role = "client"; break;
    case sync::Role::Solo: break;
    }
    const bool twoCols = ImGui::GetContentRegionAvail().x >= w::Px(640);
    if (twoCols && w::BeginColumns("##ov_mpkv", 2)) {
        w::NextColumn();
        w::KeyValue("Lobby", "%llu", static_cast<unsigned long long>(s.lobby));
        w::KeyValue("Host Steam ID", "%llu", static_cast<unsigned long long>(s.hostId));
        w::NextColumn();
        w::KeyValue("Your slot", "%d", s.localSlot);
        w::KeyValue("Paradox link", "%s", role);
        w::EndColumns();
    } else {
        w::KeyValue("Lobby", "%llu", static_cast<unsigned long long>(s.lobby));
        w::KeyValue("Host Steam ID", "%llu", static_cast<unsigned long long>(s.hostId));
        w::KeyValue("Your slot", "%d", s.localSlot);
        w::KeyValue("Paradox link", "%s", role);
    }
    w::VSpace(w::GapSm());

    if (s.peers.empty()) {
        w::Muted("No other players are connected.");
        w::EndCard();
        return;
    }
    const bool wide = ImGui::GetContentRegionAvail().x >= w::Px(640);
    if (w::BeginTable("##ov_peers", wide ? 5 : 4, 0, 0.0f, true)) {
        w::TableColumn("Slot", w::Px(48), w::Align::Right);
        w::TableColumn("Player", -1.4f);
        w::TableColumn("Country", -1.2f);
        if (wide) w::TableColumn("Steam ID", -1.3f, w::Align::Right);
        w::TableColumn("Lag", w::Px(96), w::Align::Right);
        w::TableHeaders();
        for (const game::NetPeer& p : s.peers) {
            ImGui::PushID(p.slot);
            w::TableRow();
            ImGui::TableNextColumn();
            w::CellMono(std::to_string(p.slot).c_str());
            ImGui::TableNextColumn();
            const std::string who = (p.name.empty() ? std::string("-") : p.name) + (p.slot == s.localSlot ? " (you)" : "");
            w::CellText(who.c_str());
            ImGui::TableNextColumn();
            w::CellText(p.region ? gp::RegionNameCached(p.region).c_str() : "-");
            if (wide) {
                ImGui::TableNextColumn();
                w::CellMono(std::to_string(p.steamId).c_str(), theme::TextMuted());
            }
            ImGui::TableNextColumn();
            const int64_t lag = p.slot == s.localSlot ? 0 : static_cast<int64_t>(s.slice) - static_cast<int64_t>(p.ackSlice);
            const int64_t shown = std::max<int64_t>(0, lag);
            const std::string txt = w::Number(static_cast<double>(shown)) + " min";
            const bool behind = s.delay > 2 && lag > static_cast<int64_t>(s.delay) - 2;
            w::CellMono(txt.c_str(), behind ? theme::Warn() : theme::TextMuted());
            if (behind && ImGui::IsItemHovered()) ImGui::SetTooltip("This player is holding the lockstep barrier (the game waits for them).");
            ImGui::PopID();
        }
        w::EndTable();
    }
    w::EndCard();
}

void DrawOverview() {
    Snapshot& s = Snap();
    Refresh(s);
    DrawSession(s);
    w::CardGap();
    DrawNation(s);
    w::CardGap();
    DrawModifiers(s);
    if (s.mp) {
        w::CardGap();
        DrawPeers(s);
    }
    if (!game::Caps().lockstep && !s.mp) {
        w::VSpace(w::GapSm());
        w::Caption("Lockstep command injection is unavailable: edits work in single player only.");
    }
}

bool OverviewAvailable() { return game::InGame() && game::Caps().read; }

} // namespace

void RegisterOverviewPage() {
    RegisterPage(Page{"overview", "Overview", "Game", "Your nation and the session at a glance", &DrawOverview, &OverviewAvailable});
}

} // namespace sc::ui
