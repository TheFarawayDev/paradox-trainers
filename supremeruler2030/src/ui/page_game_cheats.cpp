// World > Cheats (FEATURES_SPEC 2.1): game-wide cheat toggles (kSetCheatBits, synced, host only in
// multiplayer), one-shot cheats (treasury shortcuts, enemy focus, elections), the local map reveal, a link
// to the per-country modifiers and the single-player console. Every synced change goes through
// sc::edits; the page itself never writes game memory (the map reveal and the console are the edits
// layer's local-only helpers).
#include "ui/ui.h"
#include "core/core.h"
#include "game/game.h"
#include "game/edits.h"
#include "game/mods.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace sc::ui {
void RegisterCheatsPage();
namespace detail { void Navigate(const char* pageId); }   // ui.cpp

namespace {

constexpr double kPendingSeconds = 4.0;    // show the requested state until the lockstep apply lands
constexpr size_t kHistoryMax = 8;
constexpr float  kBadgeH = 20.0f;          // height of w::Badge (ui.h), logical px

// ------------------------------------------------------------------ toggle groups (page layout only)
enum class Group : int { Construction, Time, Military, Diplomacy, Experimental, Count };
struct GroupInfo { const char* id; const char* title; const char* hint; };
constexpr GroupInfo kGroups[] = {
    {"##g_build", "Construction and production", "for every country"},
    {"##g_time", "Time and events", "for every country"},
    {"##g_mil", "Military", "for every country"},
    {"##g_dip", "Diplomacy", "computer players"},
    {"##g_exp", "Experimental", "effects not fully verified"},
};

Group GroupOf(const edits::CheatBit& b) {
    using namespace edits;
    switch (b.word) {
    case kWordCheatFlags:
        switch (b.bit) {
        case 0x2: case 0x4: case 0x20: return Group::Construction;
        case 0x8: case 0x10: return Group::Time;
        case 0x40: return Group::Diplomacy;
        case 0x1000: return Group::Experimental;
        default: return Group::Military;
        }
    case kWordCheatFlags2: return b.bit == 0x40000000u ? Group::Military : Group::Experimental;
    case kWordCheatDipFlags: return b.bit == 0x1 ? Group::Experimental : Group::Diplomacy;
    case kWordGameFlags2: return Group::Time;
    default: return Group::Military;
    }
}

// ------------------------------------------------------------------ state
struct Pending { int word; uint32_t bit; bool value; double until; };
struct HistoryEntry { std::string command, result; bool ok; };
struct RegionItem { int index; std::string name; };

struct PageState {
    int  country = 0;          // one-shot target (runtime index); 0 = follow the played country
    char regionFilter[64] = {};
    char command[128] = {};
    bool focusCommand = false;
    std::vector<Pending> pending;
    std::deque<HistoryEntry> history;
    std::vector<RegionItem> regions;
    double regionsAt = -1.0;
};

PageState& St() {
    static PageState s;
    return s;
}

ImVec4 WithAlpha(ImVec4 c, float a) { c.w *= a; return c; }

void Report(bool ok, const std::string& why, const std::string& what) {
    if (!ok) {
        Toast(ToastKind::Error, "%s refused: %s", what.c_str(), why.empty() ? "the request could not be queued" : why.c_str());
        return;
    }
    if (game::IsMultiplayer()) Toast(ToastKind::Success, "%s (applies on every PC at the next lockstep tick)", what.c_str());
    else Toast(ToastKind::Success, "%s", what.c_str());
}

// ------------------------------------------------------------------ small layout helpers
float BadgeW(const char* text) {
    ImGui::PushFont(theme::F().small);
    const float tw = ImGui::CalcTextSize(text).x;
    ImGui::PopFont();
    return std::round(tw + w::Px(w::tok::kSpace2) * 2.0f);   // w::Badge: 8 px padding per side
}

// Small muted text wrapped at an absolute window-local x (w::Caption always wraps at the content edge).
void SmallWrapped(const char* text, float wrapLocalX, ImVec4 color = ImVec4(0, 0, 0, 0)) {
    ImGui::PushFont(theme::F().small);
    ImGui::PushStyleColor(ImGuiCol_Text, color.w > 0.0f ? color : theme::TextMuted());
    ImGui::PushTextWrapPos(wrapLocalX);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

struct Tag { const char* text; ImVec4 color; };

// Settings row: title, tags and description on the left, the switch vertically centred on the right.
// Returns true when the switch was clicked (*v already flipped).
bool SettingRow(const char* id, const char* title, const char* desc, const std::vector<Tag>& tags, bool* v, bool enabled,
                const std::string& disabledWhy) {
    ImGui::PushID(id);
    const ImVec2 top = ImGui::GetCursorScreenPos();
    const float startLocalX = ImGui::GetCursorPosX();
    const float avail = ImGui::GetContentRegionAvail().x;
    const float switchW = w::ToggleW("");
    const float leftW = std::max(w::Px(160), avail - switchW - w::Gap());
    const float leftRight = top.x + leftW;

    ImGui::BeginGroup();
    {
        // Title line: the title plus tags; tags flow to a new line when they do not fit. The line is made
        // badge-tall first, so the title and the badges share one centre line.
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                            ImVec2(ImGui::GetStyle().FramePadding.x, std::max(0.0f, (w::Px(kBadgeH) - ImGui::GetFontSize()) * 0.5f)));
        ImGui::AlignTextToFramePadding();
        ImGui::PopStyleVar();
        ImGui::PushStyleColor(ImGuiCol_Text, enabled ? theme::Text() : theme::TextMuted());
        ImGui::TextUnformatted(title);
        ImGui::PopStyleColor();
        for (const Tag& t : tags) {
            const float bw = BadgeW(t.text);
            const float x = ImGui::GetItemRectMax().x + w::GapSm();
            if (x + bw <= leftRight) w::SameRow();
            w::Badge(t.text, t.color);
        }
        if (desc && *desc) SmallWrapped(desc, startLocalX + leftW);
    }
    ImGui::EndGroup();
    const float rowH = std::max(ImGui::GetItemRectSize().y, w::ControlH());

    // Switch, centred on the row.
    ImGui::SetCursorScreenPos(ImVec2(top.x + avail - switchW, std::round(top.y + (rowH - w::ControlH()) * 0.5f)));
    ImGui::BeginDisabled(!enabled);
    const bool clicked = w::Toggle("##switch", v);
    ImGui::EndDisabled();
    if (!enabled && !disabledWhy.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", disabledWhy.c_str());

    // The row occupies exactly rowH: continue below it with the normal item spacing.
    const float switchBottom = ImGui::GetItemRectMax().y;
    w::VSpace(top.y + rowH - switchBottom + ImGui::GetStyle().ItemSpacing.y);
    ImGui::PopID();
    return clicked && enabled;
}

// ------------------------------------------------------------------ region picker
const std::vector<RegionItem>& Regions(PageState& ps) {
    const double now = NowSeconds();
    if (ps.regionsAt >= 0.0 && now - ps.regionsAt < 1.0) return ps.regions;
    ps.regionsAt = now;
    ps.regions.clear();
    const int maxIdx = std::min(game::RegionMaxIndex(), 1023);
    for (int i = 1; i <= maxIdx; ++i) {
        if (!game::RegionActive(i)) continue;
        std::string n = game::RegionName(i);
        if (n.empty()) n = "Region " + std::to_string(game::RegionCvpId(i));
        ps.regions.push_back({i, std::move(n)});
    }
    std::sort(ps.regions.begin(), ps.regions.end(), [](const RegionItem& a, const RegionItem& b) {
        const int c = _stricmp(a.name.c_str(), b.name.c_str());
        return c != 0 ? c < 0 : a.index < b.index;
    });
    return ps.regions;
}

bool ContainsNoCase(std::string_view hay, const char* needle) {
    if (!needle || !*needle) return true;
    const size_t n = std::strlen(needle);
    if (n > hay.size()) return false;
    for (size_t i = 0; i + n <= hay.size(); ++i)
        if (_strnicmp(hay.data() + i, needle, n) == 0) return true;
    return false;
}

std::string RegionLabel(int index) {
    std::string n = index > 0 ? game::RegionName(index) : std::string();
    if (n.empty()) n = index > 0 ? "Region " + std::to_string(index) : std::string("None");
    if (index > 0 && index == game::PlayerRegion()) n += " (you)";
    return n;
}

void RegionPicker(PageState& ps, int* region) {
    const std::string preview = RegionLabel(*region);
    if (!w::BeginCombo("##country", preview.c_str(), ImGuiComboFlags_HeightLarge)) return;
    if (ImGui::IsWindowAppearing()) {
        ps.regionFilter[0] = '\0';
        ImGui::SetKeyboardFocusHere();
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    w::SearchBox("##filter", ps.regionFilter, sizeof ps.regionFilter, "Search countries");
    int shown = 0;
    for (const RegionItem& r : Regions(ps)) {
        if (!ContainsNoCase(r.name, ps.regionFilter)) continue;
        ++shown;
        ImGui::PushID(r.index);
        const std::string label = r.index == game::PlayerRegion() ? r.name + " (you)" : r.name;
        if (w::ComboItem(label.c_str(), r.index == *region)) *region = r.index;
        ImGui::PopID();
    }
    if (shown == 0) w::Muted("No matching country");
    w::EndCombo();
}

// ------------------------------------------------------------------ cheat state helpers
struct Access {
    bool mp = false, host = true;
    bool cheats = true;           // may change global cheats
    std::string cheatsWhy;        // tooltip when not
};

Access CurrentAccess() {
    Access a;
    a.mp = game::IsMultiplayer();
    a.host = !a.mp || game::IsHost();
    a.cheats = edits::Allowed(edits::kCatCheats, edits::Rule::Host, 0, &a.cheatsWhy);
    return a;
}

bool PendingValue(PageState& ps, int word, uint32_t bit, bool live, bool& out) {
    const double now = NowSeconds();
    for (auto it = ps.pending.begin(); it != ps.pending.end(); ++it) {
        if (it->word != word || it->bit != bit) continue;
        if (now > it->until || it->value == live) {
            ps.pending.erase(it);
            return false;
        }
        out = it->value;
        return true;
    }
    return false;
}

void SetPending(PageState& ps, int word, uint32_t bit, bool value) {
    for (Pending& p : ps.pending)
        if (p.word == word && p.bit == bit) {
            p.value = value;
            p.until = NowSeconds() + kPendingSeconds;
            return;
        }
    ps.pending.push_back({word, bit, value, NowSeconds() + kPendingSeconds});
}

int CountBits(uint32_t v) {
    int n = 0;
    for (; v; v &= v - 1) ++n;
    return n;
}

// ------------------------------------------------------------------ cards
void DrawStatusCard(const Access& a, const mods::ModState& ms) {
    int held = 0;
    std::string extra;   // held bits that are not in the whitelist (MP hygiene only)
    for (int wd = 0; wd < edits::kCheatWordCount; ++wd) {
        const uint32_t owned = ms.global.ownedMask[wd];
        held += CountBits(owned);
        uint32_t listed = 0;
        for (const edits::CheatBit& b : edits::CheatBits())
            if (b.word == wd) listed |= b.bit;
        for (uint32_t bit = 1; bit != 0; bit <<= 1) {
            if (!(owned & bit) || (listed & bit)) continue;
            char buf[64];
            std::snprintf(buf, sizeof buf, "%s bit 0x%X", edits::CheatWordName(wd), static_cast<unsigned>(bit));
            if (!extra.empty()) extra += ", ";
            extra += buf;
        }
    }

    w::BeginCard("##cheat_status");
    w::CardHeader("Cheat control", a.mp ? "multiplayer session" : "single player");
    if (w::BeginColumns("##status_cols", 3)) {
        w::NextColumn();
        w::Stat("Session", a.mp ? "Multiplayer" : "Single player", a.mp ? (a.host ? "You are the host" : "You are a client") : "Only this PC");
        w::NextColumn();
        w::Stat("Global cheats", a.cheats ? "You can change" : "Host only", a.mp ? "Synced to every player" : "Applied right away",
                a.cheats ? ImVec4(0, 0, 0, 0) : theme::Warn());
        w::NextColumn();
        const std::string n = w::Number(held);
        w::Stat("Bits held by Paradox", n.c_str(), held > 0 ? "Kept identical on every PC" : "None yet");
        w::EndColumns();
    }
    w::VSpace(w::GapSm());
    if (a.mp)
        w::Caption("Paradox holds every cheat bit at the same value on all PCs, so a console cheat typed on one PC cannot "
                   "desync the game. Bits nobody turned on here are held off.");
    else
        w::Caption("In single player Paradox only holds the cheats you change on this page, so the game's own console "
                   "keeps working for everything else.");
    if (!extra.empty()) {
        const std::string t = "Also held off: " + extra + ".";
        w::Caption(t.c_str());
    }
    w::EndCard();
}

void DrawToggleGroup(PageState& ps, Group g, const Access& a, const mods::ModState& ms) {
    const GroupInfo& gi = kGroups[static_cast<int>(g)];
    w::BeginCard(gi.id);
    w::CardHeader(gi.title, gi.hint);
    bool first = true;
    for (const edits::CheatBit& b : edits::CheatBits()) {
        if (GroupOf(b) != g) continue;
        if (!first) w::Divider();
        first = false;

        const bool available = edits::CheatWordAvailable(b.word);
        const bool live = (edits::CheatWordLive(b.word) & b.bit) != 0;
        bool shown = live;
        PendingValue(ps, b.word, b.bit, live, shown);
        const bool owned = (ms.global.ownedMask[b.word] & b.bit) != 0;
        const bool ownedOn = (ms.global.value[b.word] & b.bit) != 0;

        std::vector<Tag> tags;
        if (b.experimental) tags.push_back({"Experimental", theme::Warn()});
        if (!available) {
            tags.push_back({"Unavailable", theme::Bad()});
        } else if (b.singlePlayerOnly) {
            tags.push_back({"Single player only", theme::TextMuted()});
        } else {
            tags.push_back({"Synced", theme::Info()});
            tags.push_back({"Host only", theme::TextMuted()});
            if (owned) tags.push_back({ownedOn ? "Held on" : "Held off", ownedOn ? theme::Good() : theme::TextMuted()});
        }

        std::string why;
        bool enabled = available;
        std::string desc = b.help;
        if (!available) {
            desc = std::string("Unavailable: the ") + edits::CheatWordName(b.word) + " signature did not resolve for this game build.";
        } else if (b.singlePlayerOnly && a.mp) {
            enabled = false;
            why = "Single player only: in multiplayer it would desync the game";
        } else if (!a.cheats) {
            enabled = false;
            why = a.cheatsWhy;
        }

        char id[32];
        std::snprintf(id, sizeof id, "##bit_%d_%08X", b.word, static_cast<unsigned>(b.bit));
        if (SettingRow(id, b.label, desc.c_str(), tags, &shown, enabled, why)) {
            std::string err;
            const bool ok = edits::SetCheatBits(b.word, b.bit, shown ? b.bit : 0u, &err);
            if (ok) SetPending(ps, b.word, b.bit, shown);
            Report(ok, err, std::string(b.label) + (shown ? " on" : " off"));
        }
    }
    w::EndCard();
}

// Button that is disabled (with the reason as tooltip) when 'why' is non-empty.
bool GatedRowButton(const char* label, const std::string& why, w::ButtonKind kind = w::ButtonKind::Secondary) {
    ImGui::BeginDisabled(!why.empty());
    const bool clicked = w::RowButton(label, kind);
    ImGui::EndDisabled();
    if (!why.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", why.c_str());
    return clicked && why.empty();
}

void DrawOneShotCard(PageState& ps) {
    if (ps.country <= 0 || !game::RegionActive(ps.country)) ps.country = game::PlayerRegion();
    const int target = ps.country;
    const std::string name = target > 0 ? game::RegionName(target) : std::string();

    std::string moneyWhy, focusWhy, electWhy, electAllWhy;
    if (target <= 0) moneyWhy = focusWhy = electWhy = "Choose a country first";
    else {
        edits::Allowed(edits::kCatCountries, edits::Rule::Own, target, &moneyWhy);
        edits::Allowed(edits::kCatCheats, edits::Rule::Host, target, &focusWhy);
        edits::Allowed(edits::kCatGovernment, edits::Rule::Own, target, &electWhy);
    }
    edits::Allowed(edits::kCatCheats, edits::Rule::Host, 0, &electAllWhy);

    w::BeginCard("##oneshot");
    w::BeginCardHeader("One-shot cheats", "applied once");
    w::CardHeaderRight();
    w::Badge("Synced", theme::Info());
    w::EndCardHeader();

    w::BeginForm("##oneshot_form");
    w::FormRow("Country", "The country the actions below apply to. Defaults to the country you play.");
    RegionPicker(ps, &ps.country);

    w::FormRow("Add Money", "Adds to the treasury. Random $1T adds or removes one trillion at random.");
    w::BeginButtonRow(4);
    double delta = 0.0;
    std::string what;
    if (GatedRowButton("+$1B", moneyWhy)) delta = 1e9;
    if (GatedRowButton("+$10B", moneyWhy)) delta = 1e10;
    if (GatedRowButton("+$100B", moneyWhy)) delta = 1e11;
    if (GatedRowButton("Random $1T", moneyWhy)) {
        std::random_device rd;   // the sign is chosen here, on the submitting PC, and travels in the payload
        delta = (rd() & 1u) ? 1e12 : -1e12;
    }
    w::EndButtonRow();
    if (delta != 0.0) {
        std::string err;
        const bool ok = edits::AddTreasury(target, delta, &err);
        Report(ok, err, (delta > 0 ? "Added " + w::Money(delta) + " to " : "Removed " + w::Money(-delta) + " from ") + name);
    }

    w::FormRow("Enemy Focus", "Every country at war with this one makes it the main target of its AI. Experimental: "
                              "the target fields have not been fully verified.");
    w::BeginButtonRow(1);
    if (GatedRowButton("Make Enemies Target It", focusWhy)) {
        std::string err;
        Report(edits::Putin(target, &err), err, "Enemies now target " + name);
    }
    w::EndButtonRow();

    w::FormRow("Elections", "Moves the next election to today. Only countries whose government holds elections are affected.");
    w::BeginButtonRow(2);
    if (GatedRowButton("Hold Elections Now", electWhy)) {
        std::string err;
        Report(edits::Democracy(target, &err), err, "Elections called in " + name);
    }
    if (GatedRowButton("In every country", electAllWhy)) {
        std::string err;
        Report(edits::Democracy(0, &err), err, "Elections called in every country that holds them");
    }
    w::EndButtonRow();
    w::EndForm();

    w::VSpace(w::GapSm());
    w::Caption("Money and elections follow the host's rules for country edits: by default each player may use them for "
               "their own country. Enemy focus and elections in every country are host only.");
    w::EndCard();
}

void DrawLocalViewCard() {
    w::BeginCard("##local_view");
    w::CardHeader("Local view", "this PC only, never synced");
    std::string why;
    const bool available = edits::MapRevealAvailable(&why);
    bool revealed = edits::MapRevealed();
    std::vector<Tag> tags = {{"This PC only", theme::TextMuted()}};
    if (game::IsMultiplayer()) tags.push_back({"Host permission", theme::TextMuted()});
    const char* desc = "Removes the fog of war on your screen. Nothing changes in the game and nothing is sent to other "
                       "players. In multiplayer the host decides whether players may use it.";
    // Switching off is always possible, even after the host withdrew the permission.
    const bool enabled = available || revealed;
    if (SettingRow("##reveal", "Reveal The Whole Map", desc, tags, &revealed, enabled, why)) {
        std::string err;
        const bool ok = edits::SetMapReveal(revealed, &err);
        if (ok) Toast(ToastKind::Success, revealed ? "Map revealed on this PC" : "Map reveal switched off");
        else Toast(ToastKind::Error, "Map reveal refused: %s", err.c_str());
    }
    w::EndCard();
}

void DrawPerCountryCard() {
    w::BeginCard("##per_country");
    w::CardHeader("Cheats for one country", "persistent modifiers");
    w::Caption("Invincible units, no resupply needed, triple movement, one-day construction and build any design can be "
               "switched on for a single country on the Military page. Infinite money and frozen approval are on the "
               "Countries page. Both are synced and kept across game days.");
    w::VSpace(w::GapSm());
    w::BeginButtonRow(2);
    if (w::RowButton("Open Military")) detail::Navigate("military");
    if (w::RowButton("Open Countries")) detail::Navigate("countries");
    w::EndButtonRow();
    w::EndCard();
}

void RunCommand(PageState& ps) {
    std::string cmd = ps.command;
    while (!cmd.empty() && cmd.back() == ' ') cmd.pop_back();
    if (cmd.empty()) return;
    std::string err;
    const bool ok = edits::RunConsoleCommand(cmd.c_str(), &err);
    ps.history.push_front({cmd, ok ? std::string("Sent to the game console") : "Refused: " + err, ok});
    while (ps.history.size() > kHistoryMax) ps.history.pop_back();
    if (ok) ps.command[0] = '\0';
    else Toast(ToastKind::Error, "Console refused: %s", err.c_str());
    ps.focusCommand = true;
}

void DrawConsoleCard(PageState& ps) {
    std::string why;
    const bool available = edits::ConsoleAvailable(&why);

    w::BeginCard("##console");
    w::BeginCardHeader("Single-player console", "the game's own cheat commands");
    w::CardHeaderRight();
    w::Badge("This PC only", theme::TextMuted());
    w::EndCardHeader();

    const float runW = w::ButtonW("Run");
    w::BeginForm("##console_form", runW);
    w::FormRow("Command", "Runs a command of the game's console, for example cheat democracy. Single player only.");
    ImGui::BeginDisabled(!available);
    if (ps.focusCommand && available) {
        ImGui::SetKeyboardFocusHere();
        ps.focusCommand = false;
    }
    const bool enter = ImGui::InputTextWithHint("##command", "For example: cheat democracy", ps.command, sizeof ps.command,
                                                ImGuiInputTextFlags_EnterReturnsTrue);
    bool run = enter;
    w::FormAction();
    run |= w::PrimaryButton("Run", ImVec2(w::FormActionW(), 0.0f));
    ImGui::EndDisabled();
    w::EndForm();
    if (run && available) RunCommand(ps);

    w::VSpace(w::GapSm());
    if (!available) {
        const std::string t = why.empty() ? std::string("The console is unavailable.") : why + ".";
        w::Caption(t.c_str());
    } else {
        w::Caption("Running a command turns on the game's cheats allowed setting for this game. Commands are not synced "
                   "and do not work in multiplayer.");
    }

    if (!ps.history.empty()) {
        w::VSpace(w::GapSm());
        if (w::BeginTable("##console_history", 2, 0, 0.0f, true)) {
            w::TableColumn("Recent commands", -1.4f);
            w::TableColumn("Result", -1.0f);
            w::TableHeaders();
            for (size_t i = 0; i < ps.history.size(); ++i) {
                const HistoryEntry& h = ps.history[i];
                ImGui::PushID(static_cast<int>(i));
                w::TableRow();
                ImGui::TableNextColumn();
                w::CellMono(h.command.c_str());
                ImGui::TableNextColumn();
                w::CellText(h.result.c_str(), h.ok ? theme::TextMuted() : theme::Bad());
                ImGui::PopID();
            }
            w::EndTable();
        }
    }
    w::EndCard();
}

void DrawCheats() {
    PageState& ps = St();
    const Access a = CurrentAccess();
    static mods::ModState ms;          // copied only when the replicated state (or the session kind) changed
    static uint64_t msKey = ~0ull;
    if (const uint64_t key = (static_cast<uint64_t>(mods::Revision()) << 1) | (a.mp ? 1u : 0u); key != msKey) {
        ms = mods::Snapshot();
        msKey = key;
    }

    DrawStatusCard(a, ms);
    for (int g = 0; g < static_cast<int>(Group::Count); ++g) {
        w::CardGap();
        DrawToggleGroup(ps, static_cast<Group>(g), a, ms);
    }
    w::CardGap();
    DrawOneShotCard(ps);
    w::CardGap();
    DrawLocalViewCard();
    w::CardGap();
    DrawPerCountryCard();
    w::CardGap();
    DrawConsoleCard(ps);
}

bool CheatsAvailable() { return game::InGame() && game::Caps().read; }

} // namespace

void RegisterCheatsPage() {
    RegisterPage(Page{"cheats", "Cheats", "World", "Game-wide cheats, applied on every PC", &DrawCheats, &CheatsAvailable});
}

} // namespace sc::ui
