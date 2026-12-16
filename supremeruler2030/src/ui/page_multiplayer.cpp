// Multiplayer > Multiplayer sync: how every player's game is kept identical (FEATURES_SPEC 2.9).
//
// Cards, top to bottom:
//   Sync status       transport, players, game state and edit counters at a glance
//   Connection        Steam, host / join / invite, friends (first in single player, last otherwise)
//   Players           the match's players, their Paradox state and last compared checkpoint
//   Host policy       N1: which feature areas other players may use (kSetPolicy, read-only for clients)
//   Paradox state     N2: the replicated persistent modifiers, re-send / clear (host)
//   Cheat hygiene     N3: owned cheat bits, enforced vs live value
//   Desync watchdog   N4: counters, divergences, check and repair
//   Session log       N5: every edit, refusal and warning, as seen on every PC
//   Sync settings     transport mode, watchdog cadence, client edits switch, channel
// Everything comes from sc::sync / sc::steam / sc::mods / the edits read helpers; no game memory access.
#include "ui/ui.h"
#include "core/core.h"
#include "game/edits.h"
#include "game/game.h"
#include "game/mods.h"
#include "net/steam.h"
#include "net/sync.h"
#include "net/sync_detail.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

namespace sc::ui {
namespace {

using LockstepStatus = sync::detail::LockstepStatus;

// ---------------------------------------------------------------- small helpers
const char* RoleName(sync::Role r) {
    switch (r) {
    case sync::Role::Solo:   return "Single player";
    case sync::Role::Host:   return "Host";
    case sync::Role::Client: return "Client";
    }
    return "Unknown";
}

ImVec4 RoleColor(sync::Role r) {
    return r == sync::Role::Host ? theme::Accent() : r == sync::Role::Client ? theme::Good() : theme::TextMuted();
}

const char* FallbackReason(const LockstepStatus& ls) {
    if (ls.active) return nullptr;
    if (!ls.available) return "Lockstep is unavailable: the game's command-queue hooks did not resolve (see Tools > Offsets).";
    if (!ls.preferred) return "Lockstep is turned off in the sync settings below.";
    return nullptr;
}

std::string PlayerName(const std::string& name, uint64_t id) { return name.empty() ? w::Hex(id) : name; }

ImVec4 KindColor(uint8_t kind) {
    switch (kind) {
    case 1:  return theme::Text();
    case 2:  return theme::Warn();
    case 3:  return theme::Bad();
    default: return theme::TextMuted();
    }
}

// "12 s ago", "3 min ago"
std::string Ago(double seconds) {
    char buf[48];
    if (seconds < 0) seconds = 0;
    if (seconds < 90) std::snprintf(buf, sizeof buf, "%.0f s ago", seconds);
    else if (seconds < 5400) std::snprintf(buf, sizeof buf, "%.0f min ago", seconds / 60.0);
    else std::snprintf(buf, sizeof buf, "%.1f h ago", seconds / 3600.0);
    return buf;
}

// Event times are NowSeconds()-based; show them as local wall-clock time.
std::string WallClock(double eventTime, double nowSec, std::time_t nowWall) {
    const std::time_t t = nowWall - (std::time_t)std::max(0.0, nowSec - eventTime);
    std::tm tm{};
    localtime_s(&tm, &t);
    char buf[16];
    std::snprintf(buf, sizeof buf, "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
    return buf;
}

// Event text can come from other Paradox builds: replace the common typographic symbols with plain words
// so the log stays ASCII (arrows, dashes, dots, ellipsis), and never show a negative zero.
std::string PlainText(const std::string& in) {
    struct Rep { const char* from; const char* to; };
    static const Rep kReps[] = {
        {"\xE2\x86\x92", "to"}, {"\xE2\x86\x90", "from"}, {"\xE2\x80\x94", "-"}, {"\xE2\x80\x93", "-"},
        {"\xC2\xB7", "-"},      {"\xE2\x80\xA6", "..."},  {"\xC3\x97", "x"},     {"\xE2\x80\xA2", "-"},
    };
    std::string s = in;
    for (const Rep& r : kReps) {
        const size_t n = std::strlen(r.from);
        for (size_t p = s.find(r.from); p != std::string::npos; p = s.find(r.from, p)) {
            s.replace(p, n, r.to);
            p += std::strlen(r.to);
        }
    }
    for (const char* nz : {"-0.000", "-0.00", "-0.0"}) {
        const size_t n = std::strlen(nz);
        for (size_t p = s.find(nz); p != std::string::npos; p = s.find(nz, p)) {
            const bool digitAfter = p + n < s.size() && std::isdigit(static_cast<unsigned char>(s[p + n]));
            const bool numBefore = p > 0 && (std::isdigit(static_cast<unsigned char>(s[p - 1])) || s[p - 1] == '.');
            if (!digitAfter && !numBefore) s.erase(p, 1);
            else p += n;
        }
    }
    return s;
}

// Accepts a bare SteamID64 or anything containing one (e.g. a steamcommunity.com/profiles/... URL).
uint64_t ParseSteamId(const char* text) {
    std::string best, cur;
    for (const char* p = text;; ++p) {
        if (*p && std::isdigit((unsigned char)*p)) { cur += *p; continue; }
        if (cur.size() > best.size()) best = cur;
        cur.clear();
        if (!*p) break;
    }
    if (best.size() != 17) return 0;
    const uint64_t v = std::strtoull(best.c_str(), nullptr, 10);
    // Individual account in the public universe: 76561197960265728 + 32-bit account id.
    constexpr uint64_t kIndividualBase = 76561197960265728ull;
    if (v <= kIndividualBase || v - kIndividualBase > 0xFFFFFFFFull) return 0;
    return v;
}

bool ContainsNoCase(const std::string& hay, const char* needle) {
    if (!*needle) return true;
    const size_t n = std::strlen(needle);
    for (size_t i = 0; i + n <= hay.size(); ++i) {
        size_t j = 0;
        while (j < n && std::tolower((unsigned char)hay[i + j]) == std::tolower((unsigned char)needle[j])) ++j;
        if (j == n) return true;
    }
    return false;
}

int PopCount(uint32_t v) {
    int n = 0;
    while (v) { v &= v - 1; ++n; }
    return n;
}

std::string RegionByCvp(uint16_t cvp) {
    const int idx = game::RegionIndexFromCvp(cvp);
    std::string n = idx > 0 ? game::RegionName(idx) : std::string();
    return n.empty() ? "Region " + std::to_string(cvp) : n;
}

void Tip(const std::string& text, bool disabledToo = true) {
    if (text.empty()) return;
    if (ImGui::IsItemHovered(disabledToo ? ImGuiHoveredFlags_AllowWhenDisabled : 0)) ImGui::SetTooltip("%s", text.c_str());
}

// ---------------------------------------------------------------- page state
struct PolicyDraft {
    bool     editing = false;   // the host changed something that is not applied yet
    uint32_t cats = mods::kDefaultClientCategories;
    uint8_t  flags = mods::kDefaultPolicyFlags;
};

struct PageState {
    // Steam status / friends (refreshed on a timer, not every frame)
    double steamCheckedAt = -100.0;
    bool   steamReady = false;
    std::string steamError, persona;
    double friendsAt = -100.0;
    std::vector<steam::FriendInGame> friends;
    // inputs
    char idInput[96] = {};
    char logSearch[96] = {};
    int  logFilter = 0;            // 0 all, 1 edits, 2 problems
    bool autoScroll = true;
    size_t lastLogCount = 0;
    double lastLogTime = -1.0;     // time of the newest event seen (the log is capped, so count alone stalls)
    bool   settingsDirty = false;  // saved once no widget is being dragged/typed into
    PolicyDraft policy;
    // replicated state (rebuilt when the revision changes)
    uint32_t stateRev = 0xFFFFFFFFu;
    double   stateAt = -1.0;
    mods::ModState state;
};

PageState& St() {
    static PageState s;
    return s;
}

void RefreshSteam(PageState& s) {
    const double t = ImGui::GetTime();
    if (t - s.steamCheckedAt >= 1.0) {
        s.steamCheckedAt = t;
        s.steamReady = steam::Init();
        s.steamError = s.steamReady ? std::string() : steam::LastError();
        if (s.steamReady && s.persona.empty()) s.persona = steam::PersonaName();
    }
    if (s.steamReady && t - s.friendsAt >= 3.0) {
        s.friendsAt = t;
        s.friends = steam::FriendsPlayingThisGame();
    }
}

void RefreshState(PageState& s) {
    const uint32_t rev = mods::Revision();
    const double now = NowSeconds();
    if (rev == s.stateRev && s.stateAt >= 0.0 && now - s.stateAt < 1.0) return;
    s.stateRev = rev;
    s.stateAt = now;
    s.state = mods::Snapshot();
}

bool MpHost() { return game::IsMultiplayer() && game::IsHost(); }

// ---------------------------------------------------------------- status card
struct Health {
    int  players = 0, ready = 0;
    int  open = 0;          // open divergences
    bool compared = false;  // at least one comparison happened
};

Health ComputeHealth(sync::Role role, const std::vector<sync::Peer>& peers, const sync::Stats& st, const LockstepStatus& ls,
                     const std::vector<sync::Divergence>& divs) {
    Health h;
    if (ls.active) {
        h.players = static_cast<int>(ls.players.size());
        for (auto& p : ls.players) h.ready += (p.paradox && p.compatible) ? 1 : 0;
        h.compared = role == sync::Role::Client ? ls.hostCompared : false;
        for (auto& p : ls.players) h.compared |= p.compared;
    } else {
        h.players = static_cast<int>(peers.size()) + (role != sync::Role::Solo ? 1 : 0);
        h.ready = (role != sync::Role::Solo ? 1 : 0);
        for (auto& p : peers) h.ready += (p.connected && p.compatible) ? 1 : 0;
        h.compared = st.hashChecks > 0;
    }
    for (auto& d : divs) h.open += d.repaired ? 0 : 1;
    if (role == sync::Role::Client && ls.active && ls.hostCompared && !ls.inSyncWithHost && h.open == 0) h.open = 1;
    return h;
}

void DrawStatusCard(sync::Role role, const sync::Stats& st, const LockstepStatus& ls, const Health& h) {
    w::BeginCard("##mp_status");
    w::BeginCardHeader("Sync status", role == sync::Role::Solo ? "not in a multiplayer session" : nullptr);
    if (role != sync::Role::Solo) {
        w::Badge(RoleName(role), RoleColor(role));
        char sid[32];
        std::snprintf(sid, sizeof sid, "Session %08X", sync::SessionId());
        w::SameRow();
        w::Badge(sid, theme::TextMuted());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Every player in the same session shows the same id.");
    }
    w::EndCardHeader();

    const int cols = ImGui::GetContentRegionAvail().x >= w::Px(600) ? 4 : 2;
    if (w::BeginColumns("##mp_stats", cols)) {
        char v[64], sub[96];
        w::NextColumn();
        if (ls.active) w::Stat("Transport", "Lockstep", "the game's own command queue", theme::Good());
        else if (role != sync::Role::Solo) w::Stat("Transport", "Barrier", "Paradox fallback protocol", theme::Warn());
        else if (ls.gameMultiplayer) w::Stat("Transport", "Waiting", "for the game's host", theme::Warn());
        else w::Stat("Transport", "Direct", "single player, edits apply at once");

        w::NextColumn();
        if (h.players > 0) {
            std::snprintf(v, sizeof v, "%d of %d", h.ready, h.players);
            w::Stat("Players ready", v, h.ready == h.players ? "all run a compatible Paradox" : "some players are not ready",
                    h.ready == h.players ? ImVec4(0, 0, 0, 0) : theme::Warn());
        } else {
            w::Stat("Players ready", "-", "no other players");
        }

        w::NextColumn();
        if (role == sync::Role::Solo) w::Stat("Game state", "-", "nothing to compare");
        else if (h.open > 0) {
            std::snprintf(v, sizeof v, "%d %s", h.open, h.open == 1 ? "difference" : "differences");
            w::Stat("Game state", v, role == sync::Role::Host ? "repair from your game below" : "the host is repairing it", theme::Bad());
        } else if (h.compared) {
            const std::string when = st.lastHashCheck > 0 ? "checked " + Ago(NowSeconds() - st.lastHashCheck) : "every checkpoint matched";
            w::Stat("Game state", "In sync", when.c_str(), theme::Good());
        } else w::Stat("Game state", "Not checked", "waiting for the first checkpoint");

        w::NextColumn();
        std::snprintf(v, sizeof v, "%s", w::Number(static_cast<double>(st.committed)).c_str());
        if (st.failed || st.rejected)
            std::snprintf(sub, sizeof sub, "%u applied here, %u failed, %u refused", st.applied, st.failed, st.rejected);
        else std::snprintf(sub, sizeof sub, "%u applied here", st.applied);
        w::Stat("Edits", v, sub, st.failed ? theme::Bad() : ImVec4(0, 0, 0, 0));
        w::EndColumns();
    }
    w::VSpace(w::Gap());
    if (ls.active)
        w::Caption("Every edit and every modifier travels through the game's own command queue and is applied on every PC at "
                   "the same game minute. The watchdog hashes every game at the same minute and repairs differences from the host.");
    else if (role != sync::Role::Solo)
        w::Caption("Edits go through the host, which pauses every game at the same tick, applies the edit everywhere and "
                   "resumes. The watchdog compares every game and repairs differences from the host.");
    else
        w::Caption("In a multiplayer match every edit and modifier is applied on all PCs at the same game minute. Every "
                   "player needs Paradox loaded; all edits are shown to everyone in the session log.");
    if (const char* why = FallbackReason(ls); why && (ls.gameMultiplayer || role != sync::Role::Solo)) {
        w::VSpace(w::GapSm());
        w::Caption(why);
    }
    if (!ls.blockReason.empty()) {
        w::VSpace(w::GapSm());
        w::Badge("Edits paused", theme::Warn());
        w::SameRow();
        w::Muted(ls.blockReason.c_str());
    }
    w::EndCard();
}

// ---------------------------------------------------------------- connection card
void DrawConnectionCard(PageState& s, sync::Role role, const LockstepStatus& ls) {
    const bool lockstepRoles = ls.active || (ls.available && ls.preferred && ls.gameMultiplayer);
    w::BeginCard("##mp_connection");
    w::BeginCardHeader("Connection", lockstepRoles ? "roles follow the game" : "Steam session between the players");
    w::CardHeaderRight();
    if (!lockstepRoles) {
        if (role == sync::Role::Solo) {
            ImGui::BeginDisabled(!s.steamReady);
            if (w::PrimaryButton("Host session")) {
                if (sync::Host()) Toast(ToastKind::Success, "You are hosting. Players in your game are invited automatically.");
                else Toast(ToastKind::Error, "Could not host: %s", steam::LastError().c_str());
            }
            ImGui::EndDisabled();
            Tip(s.steamReady ? "" : "Steam is not available");
        } else if (w::DangerButton(role == sync::Role::Host ? "End session" : "Leave session",
                                   role == sync::Role::Host
                                       ? "End the session for every player? Edits are disabled until someone hosts again."
                                       : "Leave the session? You cannot make edits in this match until you rejoin.")) {
            sync::Leave();
            Toast(ToastKind::Info, "Left the Paradox session");
        }
    }
    w::EndCardHeader();

    const bool host = role == sync::Role::Host;
    const bool showId = role != sync::Role::Client && !lockstepRoles;
    w::BeginForm("##mp_conn_form", showId ? w::ButtonW(host ? "Invite" : "Join") : 0.0f);
    if (s.steamReady) {
        const std::string line = "Connected as " + (s.persona.empty() ? std::string("you") : s.persona);
        w::FormText("Steam", line.c_str(), theme::Good());
    } else {
        const std::string line = "Unavailable: " + (s.steamError.empty() ? std::string("not running") : s.steamError);
        w::FormText("Steam", line.c_str(), theme::Bad());
    }
    if (role != sync::Role::Solo) {
        const uint64_t hostId = sync::HostId();
        std::string hostName = host ? std::string("You") : steam::FriendName(hostId);
        if (hostName.empty())
            for (auto& p : sync::Peers())
                if (p.id == hostId) hostName = p.name;
        w::FormText("Host", hostName.empty() ? w::Hex(hostId).c_str() : hostName.c_str());
    }
    if (showId) {
        w::FormRow(host ? "Invite a player" : "Join by Steam ID", "SteamID64 (17 digits) or a steamcommunity.com profile link");
        ImGui::BeginDisabled(!s.steamReady);
        const bool enter = ImGui::InputTextWithHint("##mp_id", "76561198000000000", s.idInput, sizeof s.idInput,
                                                    ImGuiInputTextFlags_EnterReturnsTrue);
        bool click = false;
        if (w::FormAction()) click = w::SecondaryButton(host ? "Invite" : "Join", ImVec2(w::FormActionW(), 0.0f));
        ImGui::EndDisabled();
        if (enter || click) {
            const uint64_t id = ParseSteamId(s.idInput);
            if (!id) {
                Toast(ToastKind::Warning, "That is not a SteamID64 (17 digits, starts with 7656)");
            } else if (host) {
                sync::InvitePeer(id);
                Toast(ToastKind::Info, "Invitation sent");
                s.idInput[0] = '\0';
            } else if (sync::Join(id)) {
                Toast(ToastKind::Info, "Connecting");
                s.idInput[0] = '\0';
            } else {
                Toast(ToastKind::Error, "Could not join that player");
            }
        }
    }
    w::EndForm();
    w::VSpace(w::GapSm());
    if (lockstepRoles)
        w::Caption("The match's host is the Paradox host and every player with Paradox takes part automatically. "
                   "There is nothing to host or join.");
    else if (role == sync::Role::Solo)
        w::Caption("The host's game is the reference copy: every edit goes through the host, and the watchdog repairs the "
                   "other players from it. Usually the player who hosts the Supreme Ruler match hosts the session.");

    // Friends playing this game
    w::VSpace(w::Gap());
    w::CardHeader("Friends in Supreme Ruler 2030");
    if (!s.steamReady) {
        w::Muted("Steam is not available.");
    } else if (s.friends.empty()) {
        w::Caption("No friends are playing right now. Players in your match are connected automatically once one of you hosts.");
    } else {
        const bool buttons = !lockstepRoles && role != sync::Role::Client;
        const float actW = std::max(w::ButtonW("Invite"), w::ButtonW("Join"));
        if (w::BeginTable("##mp_friends", 3, 0, 0.0f, !buttons)) {
            w::TableColumn("Friend", -1.5f);
            w::TableColumn("Status", -1.0f);
            w::TableColumn(buttons ? "##action" : "In your match", buttons ? actW : w::Px(120), w::Align::Right);
            w::TableHeaders();
            const uint64_t hostId = sync::HostId();
            for (auto& f : s.friends) {
                ImGui::PushID((const void*)(uintptr_t)f.id);
                w::TableRow();
                ImGui::TableNextColumn();
                w::CellText(f.name.empty() ? w::Hex(f.id).c_str() : f.name.c_str());
                ImGui::TableNextColumn();
                w::CellText(f.lobby ? "In a lobby" : "Playing", theme::TextMuted());
                ImGui::TableNextColumn();
                bool inMatch = false;
                for (auto& p : ls.players) inMatch |= p.id == f.id;
                if (role == sync::Role::Client && f.id == hostId) {
                    w::CellText("Your host", theme::Good());
                } else if (!buttons) {
                    w::CellText(inMatch ? "Yes" : "No", inMatch ? theme::Text() : theme::TextMuted());
                } else if (host) {
                    if (w::SecondaryButton("Invite", ImVec2(-FLT_MIN, 0.0f))) {
                        sync::InvitePeer(f.id);
                        Toast(ToastKind::Info, "Invited %s", f.name.c_str());
                    }
                } else if (w::SecondaryButton("Join", ImVec2(-FLT_MIN, 0.0f))) {
                    if (sync::Join(f.id)) Toast(ToastKind::Info, "Connecting to %s", f.name.c_str());
                    else Toast(ToastKind::Error, "Could not join %s", f.name.c_str());
                }
                ImGui::PopID();
            }
            w::EndTable();
        }
    }
    w::EndCard();
}

// ---------------------------------------------------------------- players card
ImVec4 StateBadgeColor(const char* text) {
    if (!std::strcmp(text, "In sync")) return theme::Good();
    if (!std::strcmp(text, "Diverged")) return theme::Bad();
    if (!std::strcmp(text, "Reference")) return theme::Accent();
    return theme::TextMuted();
}

void StateCell(const char* text) {
    if (!std::strcmp(text, "-")) w::CellText("-", theme::TextMuted());
    else w::Badge(text, StateBadgeColor(text));
}

void DrawGamePlayers(sync::Role role, const std::vector<sync::Peer>& peers, const LockstepStatus& ls) {
    int with = 0;
    for (auto& p : ls.players)
        if (p.paradox && p.compatible) ++with;
    char hint[96];
    std::snprintf(hint, sizeof hint, "%d of %d run a compatible Paradox", with, (int)ls.players.size());
    w::CardHeader("Players in this match", hint);
    const bool wide = ImGui::GetContentRegionAvail().x >= w::Px(620);
    if (!w::BeginTable("##mp_game_players", wide ? 6 : 4, 0, 0.0f, true)) return;
    w::TableColumn("Player", -2.0f);
    w::TableColumn("Paradox", -1.2f);
    w::TableColumn("Ping", w::Px(72), w::Align::Right);
    if (wide) {
        w::TableColumn("Game minute", w::Px(104), w::Align::Right);
        w::TableColumn("Compared at", w::Px(104), w::Align::Right);
    }
    w::TableColumn("Game state", w::Px(96));
    w::TableHeaders();
    const bool host = role == sync::Role::Host;
    for (auto& lp : ls.players) {
        const sync::Peer* peer = nullptr;
        for (auto& p : peers)
            if (p.id == lp.id) peer = &p;
        ImGui::PushID((const void*)(uintptr_t)lp.id);
        w::TableRow();
        ImGui::TableNextColumn();
        std::string name = PlayerName(lp.name, lp.id);
        if (lp.self) name += " (you)";
        if (lp.gameHost) name += ", host";
        w::CellText(name.c_str());

        ImGui::TableNextColumn();
        const ImVec4 col = !lp.paradox ? theme::Warn() : lp.compatible ? theme::Good() : theme::Bad();
        w::CellText(!lp.paradox ? "Not answering" : lp.compatible ? "Ready" : "Incompatible", col);
        if (!lp.reason.empty() && (!lp.paradox || !lp.compatible) && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", lp.reason.c_str());

        char buf[48];
        ImGui::TableNextColumn();
        if (peer && peer->connected && peer->pingMs >= 0) std::snprintf(buf, sizeof buf, "%d ms", peer->pingMs);
        else std::snprintf(buf, sizeof buf, "-");
        w::CellMono(buf, peer && peer->pingMs > 250 ? theme::Warn() : theme::Text());

        if (wide) {
            ImGui::TableNextColumn();
            if (lp.self && ls.haveSlice) w::CellMono(w::Number((double)ls.lastSlice).c_str());
            else w::CellMono(peer && peer->connected ? w::Number((double)peer->lastTick).c_str() : "-");
            ImGui::TableNextColumn();
            w::CellMono(lp.compared ? w::Number((double)lp.lastComparedSlice).c_str() : "-", theme::TextMuted());
        }

        ImGui::TableNextColumn();
        const char* state = "-";
        if (lp.self && host) state = "Reference";
        else if (lp.self) state = !ls.hostCompared ? "Not checked" : ls.inSyncWithHost ? "In sync" : "Diverged";
        else if (!lp.paradox || !lp.compatible) state = "-";
        else if (host && !lp.compared) state = "Not checked";
        else if (!host && !lp.gameHost) state = lp.inSync ? "-" : "Diverged";
        else if (!host && !ls.hostCompared) state = "Not checked";
        else state = lp.inSync ? "In sync" : "Diverged";
        StateCell(state);
        ImGui::PopID();
    }
    w::EndTable();
}

void DrawPlayersCard(sync::Role role, const std::vector<sync::Peer>& peers, const sync::Stats& st, const LockstepStatus& ls) {
    w::BeginCard("##mp_players");
    if (ls.active) {
        DrawGamePlayers(role, peers, ls);
        w::EndCard();
        return;
    }
    int connected = 0;
    for (auto& p : peers)
        if (p.connected) ++connected;
    char hint[64];
    std::snprintf(hint, sizeof hint, "%d of %d connected", connected, (int)peers.size());
    w::CardHeader("Players", peers.empty() ? nullptr : hint);

    if (peers.empty()) {
        w::EmptyState(role == sync::Role::Solo ? "Not in a session" : "No other players yet",
                      role == sync::Role::Solo
                          ? "Start or join a multiplayer match. Every player needs Paradox loaded."
                          : "Players in your match are invited automatically. You can also invite someone by Steam ID.");
        w::EndCard();
        return;
    }

    const bool wide = ImGui::GetContentRegionAvail().x >= w::Px(620);
    if (w::BeginTable("##mp_peers", wide ? 6 : 4, 0, 0.0f, true)) {
        w::TableColumn("Player", -2.0f);
        w::TableColumn("Status", -1.2f);
        w::TableColumn("Ping", w::Px(72), w::Align::Right);
        if (wide) {
            w::TableColumn("Tick", w::Px(104), w::Align::Right);
            w::TableColumn("Last edit", w::Px(80), w::Align::Right);
        }
        w::TableColumn("Game state", w::Px(96));
        w::TableHeaders();
        for (auto& p : peers) {
            ImGui::PushID((const void*)(uintptr_t)p.id);
            w::TableRow();
            const ImVec4 col = !p.connected ? theme::Warn() : p.compatible ? theme::Good() : theme::Bad();
            ImGui::TableNextColumn();
            std::string name = p.name.empty() ? w::Hex(p.id) : p.name;
            if (p.id == sync::HostId()) name += ", host";
            w::CellText(name.c_str());
            ImGui::TableNextColumn();
            w::CellText(!p.connected ? "Waiting" : p.compatible ? "Connected" : "Incompatible", col);
            if (!p.incompatibleReason.empty() && (!p.connected || !p.compatible) && ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", p.incompatibleReason.c_str());
            char buf[48];
            ImGui::TableNextColumn();
            if (p.pingMs >= 0) std::snprintf(buf, sizeof buf, "%d ms", p.pingMs);
            else std::snprintf(buf, sizeof buf, "-");
            w::CellMono(buf, p.pingMs > 250 ? theme::Warn() : theme::Text());
            if (wide) {
                ImGui::TableNextColumn();
                w::CellMono(p.connected ? w::Number((double)p.lastTick).c_str() : "-");
                ImGui::TableNextColumn();
                if (p.lastAckSeq) std::snprintf(buf, sizeof buf, "#%u", p.lastAckSeq);
                else std::snprintf(buf, sizeof buf, "-");
                w::CellMono(buf, theme::TextMuted());
            }
            ImGui::TableNextColumn();
            StateCell(!p.connected || !p.compatible ? "-" : st.hashChecks == 0 ? "Not checked" : p.inSync ? "In sync" : "Diverged");
            ImGui::PopID();
        }
        w::EndTable();
    }
    w::EndCard();
}

// ---------------------------------------------------------------- host policy (N1)
struct CategoryRow { uint32_t bit; const char* area; const char* covers; };
constexpr CategoryRow kCategories[] = {
    {edits::kCatCountries, "Countries", "Treasury, goods, country fields, revealing countries"},
    {edits::kCatGovernment, "Government", "Cabinet, leader, government type, AI stance, name and flag"},
    {edits::kCatDiplomacy, "Diplomacy", "Relations, treaties, war and peace, sanctions"},
    {edits::kCatMilitary, "Military", "Spawning units, unit values, refill"},
    {edits::kCatMap, "Map", "Roads, rails and facilities on their own hexes"},
    {edits::kCatTechnology, "Technology", "Technologies and unit designs"},
    {edits::kCatCheats, "Cheats", "Game-wide cheat toggles and one-shot cheats"},
    {edits::kCatModifiers, "Country modifiers", "Invincible, fast movement, treasury floor and other persistent modifiers"},
};

void DrawPolicyCard(PageState& s, sync::Role role) {
    const mods::Policy live = mods::CurrentPolicy();
    const bool canEdit = MpHost();
    PolicyDraft& d = s.policy;
    if (!canEdit || !d.editing) {
        d.cats = live.clientCategories;
        d.flags = live.flags;
        d.editing = false;
    }
    const bool dirty = d.cats != live.clientCategories || d.flags != live.flags;

    w::BeginCard("##mp_policy");
    w::BeginCardHeader("Host policy", "what other players may change");
    if (!canEdit) w::Badge(game::IsMultiplayer() ? "Set by the host" : "Multiplayer only", theme::Info());
    else if (dirty) w::Badge("Not applied", theme::Warn());
    if (canEdit) {
        w::CardHeaderRight();
        ImGui::BeginDisabled(!dirty);
        if (w::SecondaryButton("Discard")) d.editing = false;
        w::SameRow();
        if (w::PrimaryButton("Apply policy")) {
            std::string why;
            const bool ok = edits::SetPolicy(d.cats, d.flags, &why);
            if (ok) Toast(ToastKind::Success, "Policy sent: it applies on every PC at the next game minute");
            else Toast(ToastKind::Error, "Policy refused: %s", why.empty() ? "it could not be queued" : why.c_str());
            if (ok) d.editing = false;
        }
        ImGui::EndDisabled();
    }
    w::EndCardHeader();

    if (!sync::Config().allowClientEdits && role != sync::Role::Client) {
        w::Badge("Other players cannot edit", theme::Warn());
        w::SameRow();
        w::Muted("Turned off in the sync settings below. This policy applies once it is on.");
        w::VSpace(w::Gap());
    }

    ImGui::BeginDisabled(!canEdit);
    const float toggleW = std::max(w::ToggleW("Allowed"), w::ToggleW("Host only"));
    if (w::BeginTable("##mp_policy_tbl", 3, 0, 0.0f, false)) {
        w::TableColumn("Area", -1.0f);
        w::TableColumn("Covers", -2.6f);
        w::TableColumn("Other players", toggleW);
        w::TableHeaders();
        for (const CategoryRow& c : kCategories) {
            ImGui::PushID(static_cast<int>(c.bit));
            w::TableRow();
            ImGui::TableNextColumn();
            w::CellText(c.area);
            ImGui::TableNextColumn();
            w::CellText(c.covers, theme::TextMuted());
            ImGui::TableNextColumn();
            bool on = (d.cats & c.bit) != 0;
            if (w::Toggle(on ? "Allowed###cat" : "Host only###cat", &on)) {
                d.cats = on ? (d.cats | c.bit) : (d.cats & ~c.bit);
                d.editing = true;
            }
            ImGui::PopID();
        }
        w::EndTable();
    }
    w::VSpace(w::Gap());
    bool anyCountry = (d.flags & mods::kPolicyClientsAnyCountry) != 0;
    if (w::Toggle("Other players may edit any country", &anyCountry)) {
        d.flags = static_cast<uint8_t>(anyCountry ? (d.flags | mods::kPolicyClientsAnyCountry) : (d.flags & ~mods::kPolicyClientsAnyCountry));
        d.editing = true;
    }
    w::SameRow();
    w::Help("Off: other players may edit only the country they play. On: any country, within the areas allowed above.");
    w::VSpace(w::GapSm());
    bool reveal = (d.flags & mods::kPolicyAllowMapReveal) != 0;
    if (w::Toggle("Allow the local map reveal", &reveal)) {
        d.flags = static_cast<uint8_t>(reveal ? (d.flags | mods::kPolicyAllowMapReveal) : (d.flags & ~mods::kPolicyAllowMapReveal));
        d.editing = true;
    }
    w::SameRow();
    w::Help("Lets every player reveal the whole map on their own screen. It changes only what they see, never the game.");
    ImGui::EndDisabled();

    w::VSpace(w::Gap());
    w::Caption("Always host only: annex, liberate, colonize, map painting, war protection, world peace, relation and research "
               "locks. Every PC checks the policy when it applies an edit, so a refused edit changes nothing anywhere and is "
               "logged for everyone.");
    w::EndCard();
}

// ---------------------------------------------------------------- Paradox state (N2)
struct StateRow { std::string scope, what, setting; };

std::string InitiativeText(const mods::RegionMods& m) {
    static const char* const kDom[4] = {"land", "air", "sea", "other"};
    std::string out;
    for (int i = 0; i < 4; ++i) {
        if (m.initiative[i] == 0xFF) continue;
        if (!out.empty()) out += ", ";
        out += std::string(kDom[i]) + " " + std::to_string(m.initiative[i]);
    }
    return out.empty() ? "-" : out;
}

std::string RegionSetting(int bit, const mods::RegionMods& m) {
    switch (1u << bit) {
    case mods::kModTreasuryFloor: return "at least " + w::Money(m.treasuryFloor);
    case mods::kModFreezeApproval: return "civilian " + w::Percent(m.civApproval) + ", military " + w::Percent(m.milApproval);
    case mods::kModLockStance: {
        std::string out;
        if (m.stance != 0xFF) out = "stance " + edits::AiStanceName(m.stance);
        if (m.agenda != 0xFF) out += (out.empty() ? "" : ", ") + std::string("agenda ") + edits::AiAgendaName(m.agenda);
        return out.empty() ? "-" : out;
    }
    case mods::kModLockInitiative: return InitiativeText(m);
    case mods::kModAiColonize: {
        static const char* const kChoice[3] = {"annex", "colonize", "liberate"};
        return m.conquestChoice < 3 ? kChoice[m.conquestChoice] : "-";
    }
    default: return "on";
    }
}

std::vector<StateRow> StateRows(const mods::ModState& st) {
    std::vector<StateRow> rows;
    const mods::GlobalMods& g = st.global;
    if (g.minHexSupply > 0) rows.push_back({"Every hex", "Minimum hex supply", "level " + std::to_string(g.minHexSupply)});
    for (const edits::CheatBit& b : edits::CheatBits()) {
        if (b.word < 0 || b.word >= mods::kCheatWords) continue;
        if ((g.ownedMask[b.word] & b.bit) && (g.value[b.word] & b.bit)) rows.push_back({"Game-wide", b.label, "on"});
    }
    if (g.worldPeace.active)
        rows.push_back({"Game-wide", "World Peace", g.worldPeace.exceptCvp ? "in progress, except " + RegionByCvp(g.worldPeace.exceptCvp) : "in progress"});
    if (g.massWar.active)
        rows.push_back({"Game-wide", "Mass War", (g.massWar.mode == edits::kMassWarOnTarget ? "everyone against " : "declared by ") + RegionByCvp(g.massWar.targetCvp)});
    for (const auto& [cvp, m] : st.regions) {
        for (int bit = 0; bit < mods::kRegionModCount; ++bit)
            if (m.flags & (1u << bit)) rows.push_back({RegionByCvp(cvp), mods::RegionModName(bit), RegionSetting(bit, m)});
    }
    for (const mods::WarProtectPair& p : st.warProtectPairs)
        rows.push_back({RegionByCvp(p.a) + " and " + RegionByCvp(p.b), "War Protection", "no war between them"});
    static const char* const kRel[3] = {"diplomatic", "civilian", "war justification"};
    for (const mods::RelationLock& l : st.relationLocks)
        rows.push_back({RegionByCvp(l.a) + " to " + RegionByCvp(l.b), "Relation lock",
                        std::string(l.kind < 3 ? kRel[l.kind] : "relation") + " " + w::Signed(l.value)});
    for (const mods::ResearchLock& l : st.researchLocks) {
        const bool tech = l.kind == edits::kResearchLockTech;
        std::string what = tech ? game::TechName(l.id) : game::DesignName(l.id);
        if (what.empty()) what = "#" + std::to_string(l.id);
        rows.push_back({RegionByCvp(l.cvp), tech ? "Research lock" : "Design lock", what});
    }
    return rows;
}

void DrawStateCard(PageState& s) {
    const bool host = MpHost();
    w::BeginCard("##mp_state");
    const float needW = w::ButtonW("Re-send to everyone") + w::ButtonW("Clear all modifiers") + w::Px(420);
    w::BeginCardHeader("Paradox state", ImGui::GetContentRegionAvail().x >= needW ? "persistent modifiers, identical on every PC" : nullptr);
    w::CardHeaderRight();
    std::string why;
    ImGui::BeginDisabled(!host);
    if (w::SecondaryButton("Re-send to everyone")) {
        if (edits::SendModStateSnapshot(&why)) Toast(ToastKind::Success, "State sent: every PC replaces its copy at the next game minute");
        else Toast(ToastKind::Error, "Could not send the state: %s", why.c_str());
    }
    Tip(host ? "Replace every player's copy with yours. Done automatically after every load and when a player joins."
             : "Host only in multiplayer");
    w::SameRow();
    if (w::DangerButton("Clear all modifiers",
                        "Remove every persistent modifier, lock and cheat toggle on every PC? The host policy is kept. "
                        "Values already changed in the game stay as they are.")) {
        if (edits::ClearAllModifiers(&why)) Toast(ToastKind::Success, "Every modifier is cleared on every PC at the next game minute");
        else Toast(ToastKind::Error, "Could not clear the modifiers: %s", why.c_str());
    }
    Tip(host ? "" : "Host only in multiplayer");
    ImGui::EndDisabled();
    w::EndCardHeader();

    const std::vector<StateRow> rows = StateRows(s.state);
    if (rows.empty()) {
        w::Muted("No persistent modifiers are active.");
    } else {
        const float rowH = w::Px(28);
        const float height = rows.size() > 8 ? rowH * 9.0f : 0.0f;   // header + 8 rows, then scroll
        if (w::BeginTable("##mp_state_tbl", 3, 0, height, true)) {
            w::TableColumn("Applies to", -1.4f);
            w::TableColumn("Modifier", -1.4f);
            w::TableColumn("Setting", -1.4f);
            w::TableHeaders();
            for (size_t i = 0; i < rows.size(); ++i) {
                ImGui::PushID(static_cast<int>(i));
                w::TableRow();
                ImGui::TableNextColumn();
                w::CellText(rows[i].scope.c_str());
                ImGui::TableNextColumn();
                w::CellText(rows[i].what.c_str());
                ImGui::TableNextColumn();
                w::CellText(rows[i].setting.c_str(), theme::TextMuted());
                ImGui::PopID();
            }
            w::EndTable();
        }
    }
    w::VSpace(w::GapSm());
    char line[400];
    const uint32_t snaps = mods::SnapshotsApplied();
    std::snprintf(line, sizeof line,
                  "Changed only by lockstep commands and enforced on every PC. The host re-sends it after every load and when a "
                  "player joins (%u %s applied on this PC). The watchdog compares it as the Paradox state section.",
                  snaps, snaps == 1 ? "copy" : "copies");
    w::Caption(line);
    w::EndCard();
}

// ---------------------------------------------------------------- cheat hygiene (N3)
void DrawHygieneCard(const PageState& s) {
    const mods::GlobalMods& g = s.state.global;
    int owned = 0, differs = 0;
    uint32_t live[mods::kCheatWords] = {};
    for (int i = 0; i < mods::kCheatWords; ++i) {
        owned += PopCount(g.ownedMask[i]);
        if (!edits::CheatWordAvailable(i)) continue;
        live[i] = edits::CheatWordLive(i);
        if ((live[i] ^ g.value[i]) & g.ownedMask[i]) ++differs;
    }
    char hint[64];
    if (game::IsMultiplayer()) std::snprintf(hint, sizeof hint, "%d %s enforced on every PC", owned, owned == 1 ? "bit" : "bits");
    else std::snprintf(hint, sizeof hint, "%d %s owned by Paradox", owned, owned == 1 ? "bit" : "bits");
    w::BeginCard("##mp_hygiene");
    w::BeginCardHeader("Cheat hygiene", hint);
    if (differs) w::Badge(differs == 1 ? "1 word differs" : "Words differ", theme::Warn());
    w::EndCardHeader();

    // Narrow: the state column folds into the colour of the live value.
    const bool wide = ImGui::GetContentRegionAvail().x >= w::Px(620);
    ImGui::PushFont(theme::F().mono);
    const float hexW = std::ceil(ImGui::CalcTextSize("0x40C00000").x);
    ImGui::PopFont();
    if (w::BeginTable("##mp_hyg_tbl", wide ? 5 : 4, 0, 0.0f, true)) {
        w::TableColumn("Cheat word", -1.0f);
        w::TableColumn("Owned bits", hexW, w::Align::Right);
        w::TableColumn("Enforced", hexW, w::Align::Right);
        w::TableColumn("Live", hexW, w::Align::Right);
        if (wide) w::TableColumn("State", w::Px(96));
        w::TableHeaders();
        for (int i = 0; i < mods::kCheatWords; ++i) {
            ImGui::PushID(i);
            w::TableRow();
            const bool avail = edits::CheatWordAvailable(i);
            const uint32_t diff = (live[i] ^ g.value[i]) & g.ownedMask[i];
            ImGui::TableNextColumn();
            w::CellMono(edits::CheatWordName(i));
            ImGui::TableNextColumn();
            w::CellMono(w::Hex(g.ownedMask[i]).c_str(), g.ownedMask[i] ? theme::Text() : theme::TextMuted());
            ImGui::TableNextColumn();
            w::CellMono(w::Hex(g.value[i] & g.ownedMask[i]).c_str(), theme::TextMuted());
            ImGui::TableNextColumn();
            w::CellMono(avail ? w::Hex(live[i]).c_str() : "-", avail && diff ? theme::Warn() : theme::Text());
            if (avail && diff && ImGui::IsItemHovered())
                ImGui::SetTooltip("Owned bits %s differ from the enforced value.\nThey are reset at the next game minute.", w::Hex(diff).c_str());
            if (wide) {
                ImGui::TableNextColumn();
                if (!avail) w::Badge("Unavailable", theme::TextMuted());
                else if (diff) w::Badge("Differs", theme::Warn());
                else w::Badge("Match", theme::Good());
            }
            ImGui::PopID();
        }
        w::EndTable();
    }
    w::VSpace(w::GapSm());
    w::Caption(game::IsMultiplayer()
                   ? "Owned bits are forced to the enforced value at every game minute on every PC, so a local console toggle "
                     "cannot desync the match. A difference that does not clear within a game minute means enforcement is not running."
                   : "Single player: only the bits you set on the Cheats page are owned, so the game's own console keeps working.");
    w::EndCard();
}

// ---------------------------------------------------------------- watchdog (N4)
void DrawWatchdogCard(sync::Role role, const sync::Stats& st, const std::vector<sync::Peer>& peers, const LockstepStatus& ls,
                      const std::vector<sync::Divergence>& divs, int open) {
    const bool host = role == sync::Role::Host;
    w::BeginCard("##mp_watchdog");
    const std::string hint = st.lastHashCheck > 0 ? "last check " + Ago(NowSeconds() - st.lastHashCheck) : "no check yet";
    w::BeginCardHeader("Desync watchdog", hint.c_str());
    if (st.barrierActive) w::Badge("Syncing", theme::Accent());
    w::CardHeaderRight();
    ImGui::BeginDisabled(role == sync::Role::Solo);
    if (w::SecondaryButton(host ? (ls.active ? "Checkpoint now" : "Check now") : "Ask host to check")) {
        sync::CheckNow();
        Toast(ToastKind::Info, host ? "Checking every player's game" : "Asked the host to run a check");
    }
    ImGui::EndDisabled();
    w::SameRow();
    char repairLabel[48];
    std::snprintf(repairLabel, sizeof repairLabel, open ? "Repair %d now###repair" : "Repair now###repair", open);
    ImGui::BeginDisabled(!host || open == 0);
    if (w::PrimaryButton(repairLabel)) {
        sync::RepairNow();
        Toast(ToastKind::Info, "Repairing from the host's game");
    }
    ImGui::EndDisabled();
    Tip(host ? (open ? "" : "Nothing to repair") : "Only the host can repair");
    w::EndCardHeader();

    const int cols = ImGui::GetContentRegionAvail().x >= w::Px(600) ? 4 : 2;
    if (w::BeginColumns("##mp_wd_stats", cols)) {
        w::NextColumn();
        w::Stat("Checks", w::Number((double)st.hashChecks).c_str(), ls.active ? "checkpoint comparisons" : "state comparisons");
        w::NextColumn();
        w::Stat("Mismatches", w::Number((double)st.mismatches).c_str(), st.mismatches ? "since the session started" : "none so far",
                st.mismatches ? theme::Warn() : ImVec4(0, 0, 0, 0));
        w::NextColumn();
        w::Stat("Repaired entries", w::Number((double)st.repairs).c_str(), "copied from the host");
        w::NextColumn();
        w::Stat("Game sync errors", w::Number((double)st.gameSyncErrors).c_str(), st.gameSyncErrors ? "reported by the game" : "none reported",
                st.gameSyncErrors ? theme::Warn() : ImVec4(0, 0, 0, 0));
        w::EndColumns();
    }
    w::VSpace(w::Gap());

    if (ls.active) {
        if (ls.haveCheckpoint)
            w::KeyValue("Last checkpoint", "minute %s, every %u", w::Number((double)ls.lastCheckpointSlice).c_str(), ls.checkpointSlices);
        else
            w::KeyValue("Last checkpoint", "none yet (every %u game minutes)", ls.checkpointSlices);
        if (role == sync::Role::Client && ls.hostCompared)
            w::KeyValue("Compared with host", "%s at minute %s", ls.inSyncWithHost ? "in sync" : "differs",
                        w::Number((double)ls.hostComparedSlice).c_str());
        if (ls.pendingRepairs) w::KeyValue("Repairs in flight", "%u %s", ls.pendingRepairs, ls.pendingRepairs == 1 ? "entry" : "entries");
        if (ls.commandsIgnored) w::KeyValue("Ignored commands", "%u (malformed or unknown)", ls.commandsIgnored);
        w::VSpace(w::GapSm());
    }

    if (divs.empty()) {
        w::Caption(st.hashChecks ? "No differences. Every check matched the host's game."
                                 : "Differences appear here with the exact country, hex, unit or modifier that differs.");
    } else {
        auto peerName = [&](uint64_t id) -> std::string {
            for (auto& p : peers)
                if (p.id == id) return p.name;
            std::string n = steam::FriendName(id);
            return n.empty() ? w::Hex(id) : n;
        };
        const float rowH = w::Px(28);
        const float height = divs.size() > 6 ? rowH * 7.0f : 0.0f;
        const bool wide = ImGui::GetContentRegionAvail().x >= w::Px(560);
        if (w::BeginTable("##mp_divs", wide ? 5 : 4, 0, height, true)) {
            w::TableColumn("Section", -1.0f);
            w::TableColumn("What differs", -2.6f);
            w::TableColumn("Player", -1.0f);
            if (wide) w::TableColumn(ls.active ? "Game minute" : "Tick", w::Px(104), w::Align::Right);
            w::TableColumn("State", w::Px(112));
            w::TableHeaders();
            int row = 0;
            for (auto& d : divs) {
                ImGui::PushID(row++);
                w::TableRow();
                ImGui::TableNextColumn();
                w::CellText(d.section.c_str());
                ImGui::TableNextColumn();
                w::CellText(d.description.c_str());
                if (ImGui::IsItemHovered() && d.entry >= 0)
                    ImGui::SetTooltip("Entry %d\nHost hash %s\nPlayer hash %s", d.entry, w::Hex(d.hostHash).c_str(), w::Hex(d.peerHash).c_str());
                ImGui::TableNextColumn();
                w::CellText(peerName(d.peer).c_str());
                if (wide) {
                    ImGui::TableNextColumn();
                    w::CellMono(w::Number((double)d.tick).c_str(), theme::TextMuted());
                }
                ImGui::TableNextColumn();
                if (d.repaired) w::Badge("Repaired", theme::Good());
                else if (d.entry < 0) w::Badge("Reload needed", theme::Bad());
                else w::Badge("Open", theme::Warn());
                ImGui::PopID();
            }
            w::EndTable();
        }
    }
    w::VSpace(w::GapSm());
    w::Caption(ls.active ? "Every PC hashes its game at the same game minute (countries, map, units, diplomacy, the Paradox state and "
                           "globals). The host compares the results and repairs differing entries through the game's command queue."
                         : "The host compares every player's game state and repairs differing entries from its own game.");
    w::EndCard();
}

// ---------------------------------------------------------------- session log (N5)
void DrawLogCard(PageState& s) {
    w::BeginCard("##mp_log");
    w::CardHeader("Session log", "every edit, refusal and warning, seen by every player");

    static const char* const kFilters[] = {"All", "Edits", "Problems"};
    const float segW = w::ButtonW("Problems") * 3.0f;
    const float followW = w::ToggleW("Follow");
    const float avail = ImGui::GetContentRegionAvail().x;
    ImGui::SetNextItemWidth(std::max(w::Px(160), avail - segW - followW - w::GapSm() * 2.0f));
    w::SearchBox("##mp_log_search", s.logSearch, sizeof s.logSearch, "Filter by player or text");
    w::SameRow();
    ImGui::SetNextItemWidth(segW);
    w::Segmented("##mp_log_filter", &s.logFilter, kFilters, 3);
    w::SameRow();
    w::Toggle("Follow", &s.autoScroll);
    w::VSpace(w::GapSm());

    const std::vector<sync::EventLine> events = sync::Events(1000);
    const double nowSec = NowSeconds();
    const std::time_t nowWall = std::time(nullptr);
    std::vector<int> shown;
    shown.reserve(events.size());
    for (int i = 0; i < static_cast<int>(events.size()); ++i) {
        const sync::EventLine& e = events[static_cast<size_t>(i)];
        if (s.logFilter == 1 && e.kind != 1) continue;
        if (s.logFilter == 2 && e.kind < 2) continue;
        if (s.logSearch[0] && !ContainsNoCase(e.who, s.logSearch) && !ContainsNoCase(e.text, s.logSearch)) continue;
        shown.push_back(i);
    }

    if (shown.empty()) {
        w::Muted(events.empty() ? "Nothing yet. Edits, joins and desync reports show up here for every player."
                                : "No lines match the filter.");
    } else {
        ImGui::PushFont(theme::F().mono);
        const float timeW = std::ceil(ImGui::CalcTextSize("00:00:00").x);
        ImGui::PopFont();
        // Header + 10 rows exactly, so a list scrolled to the bottom shows whole rows only.
        if (w::BeginTable("##mp_log_tbl", 3, 0, shown.size() > 10 ? w::Px(28) * 11.0f : 0.0f, true)) {
            w::TableColumn("Time", timeW);
            w::TableColumn("Player", w::Px(112));
            w::TableColumn("Event", -1.0f);
            w::TableHeaders();
            ImGuiListClipper clip;
            clip.Begin(static_cast<int>(shown.size()), w::Px(28));
            while (clip.Step()) {
                for (int r = clip.DisplayStart; r < clip.DisplayEnd; ++r) {
                    const sync::EventLine& e = events[static_cast<size_t>(shown[static_cast<size_t>(r)])];
                    ImGui::PushID(r);
                    w::TableRow();
                    ImGui::TableNextColumn();
                    w::CellMono(WallClock(e.time, nowSec, nowWall).c_str(), theme::TextMuted());
                    ImGui::TableNextColumn();
                    w::CellText(e.who.c_str(), e.kind == 1 ? theme::Accent() : theme::Text());
                    ImGui::TableNextColumn();
                    w::CellText(PlainText(e.text).c_str(), KindColor(e.kind));
                    ImGui::PopID();
                }
            }
            const double newest = events.empty() ? -1.0 : events.back().time;
            if (s.autoScroll && (events.size() != s.lastLogCount || newest != s.lastLogTime)) ImGui::SetScrollHereY(1.0f);
            s.lastLogCount = events.size();
            s.lastLogTime = newest;
            w::EndTable();
        }
    }
    w::EndCard();
}

// ---------------------------------------------------------------- sync settings
void DrawSettingsCard(PageState& s, sync::Role role, const LockstepStatus& ls) {
    const bool client = role == sync::Role::Client;
    sync::Settings& cfg = sync::Config();
    bool changed = false;
    w::BeginCard("##mp_settings");
    w::BeginCardHeader("Sync settings", client ? "set by the host" : "shared with every player");
    if (client) w::Badge("Read only", theme::Info());
    w::EndCardHeader();

    const float numW = w::Px(w::tok::kValueW);
    ImGui::BeginDisabled(client);
    w::BeginForm("##mp_settings_form");
    w::FormRow("Apply edits",
               "Lockstep (recommended): edits ride the game's own multiplayer command queue, like a player's order. Every PC "
               "applies them at the same game minute and nothing pauses. Roles follow the game automatically.\n\n"
               "Safe: the host briefly pauses every game at the same tick, applies the edit on all PCs, then resumes.\n\n"
               "Scheduled: the edit is applied a few ticks ahead on every PC without pausing. Relies on the simulation-tick hook.");
    static const char* const kModes[] = {"Lockstep", "Safe", "Scheduled"};
    int mode = cfg.mode == sync::ApplyMode::Lockstep ? 0 : cfg.mode == sync::ApplyMode::Safe ? 1 : 2;
    ImGui::SetNextItemWidth(std::min(ImGui::CalcItemWidth(), w::ButtonW("Scheduled") * 3.0f));
    if (w::Segmented("##mode", &mode, kModes, 3)) {
        cfg.mode = mode == 0 ? sync::ApplyMode::Lockstep : mode == 1 ? sync::ApplyMode::Safe : sync::ApplyMode::Scheduled;
        changed = true;
    }

    w::FormRow("Lead ticks", "Scheduled mode: how far ahead edits are placed. Raise it if players with a high ping see edits flagged as late.");
    ImGui::SetNextItemWidth(numW);
    ImGui::BeginDisabled(cfg.mode != sync::ApplyMode::Scheduled);
    int lead = (int)cfg.leadTicks;
    if (w::InputInt("##lead", &lead, 1, 100)) { cfg.leadTicks = (uint32_t)std::clamp(lead, 1, 100); changed = true; }
    ImGui::EndDisabled();

    w::FormRow("Checkpoint every", "Lockstep: every PC hashes its game at exactly the same game minute and the host compares the "
                                   "results. 60 = once per game hour.");
    ImGui::SetNextItemWidth(numW);
    ImGui::BeginDisabled(cfg.mode != sync::ApplyMode::Lockstep);
    int checkpoint = (int)cfg.checkpointSlices;
    if (w::InputInt("##checkpoint", &checkpoint, 1, 100000)) { cfg.checkpointSlices = (uint32_t)std::clamp(checkpoint, 1, 100000); changed = true; }
    ImGui::EndDisabled();
    w::SameRow();
    ImGui::AlignTextToFramePadding();
    w::Muted("game minutes");

    w::FormRow("Barrier check every", "Fallback protocol: how often the host compares every player's game state, in seconds. "
                                      "0 turns it off. A check takes a few milliseconds and does not pause the game.");
    ImGui::BeginDisabled(ls.active);
    int interval = (int)cfg.hashIntervalSec;
    if (w::SliderInt("##interval", &interval, 0, 120, " s")) { cfg.hashIntervalSec = (uint32_t)interval; changed = true; }
    ImGui::EndDisabled();

    w::FormRow("Other players may edit", "Master switch. Off: only the host can make edits. On: other players may use the areas "
                                         "the host policy allows.");
    changed |= w::Toggle("##allowclients", &cfg.allowClientEdits);
    w::FormRow("Require every player", "Refuse edits while a player in the match has not loaded Paradox or runs an incompatible "
                                       "version. Turning this off lets edits desync that player's game.");
    changed |= w::Toggle("##requireall", &cfg.requireAllPeers);
    w::FormRow("Repair automatically", "Copy the host's values onto any player whose game drifted, for exactly the entries that differ.");
    changed |= w::Toggle("##autorepair", &cfg.autoRepair);
    w::FormRow("Pause on desync", "Pause when a difference is found that is not repaired automatically, so nobody keeps playing on a broken game.");
    changed |= w::Toggle("##pausedesync", &cfg.pauseOnDesync);
    w::EndForm();
    ImGui::EndDisabled();

    w::BeginForm("##mp_channel_form");
    w::FormRow("Network channel", "Steam message channel used by Paradox. Every player must use the same value. Change it only if "
                                  "another mod uses the same channel. Locked while in a session.");
    ImGui::SetNextItemWidth(numW);
    ImGui::BeginDisabled(role != sync::Role::Solo);
    int channel = cfg.channel;
    if (w::InputInt("##channel", &channel, 1, 0x7FFFFFFF)) { cfg.channel = std::clamp(channel, 1, 0x7FFFFFFF); changed = true; }
    ImGui::EndDisabled();
    w::EndForm();

    if (cfg.mode == sync::ApplyMode::Lockstep && !ls.available) {
        w::VSpace(w::GapSm());
        w::Caption("The game's command hooks are not available, so the Safe barrier protocol is used instead.");
    }

    // Sliders and text fields report a change every frame/keystroke; write the ini once the edit ends.
    if (changed) s.settingsDirty = true;
    if (s.settingsDirty && !ImGui::IsAnyItemActive()) {
        sync::SaveSettings();
        s.settingsDirty = false;
    }
    w::EndCard();
}

// ---------------------------------------------------------------- page
void DrawMultiplayer() {
    PageState& s = St();
    RefreshSteam(s);
    RefreshState(s);
    const sync::Role role = sync::CurrentRole();
    const std::vector<sync::Peer> peers = sync::Peers();
    const sync::Stats st = sync::GetStats();
    const LockstepStatus ls = sync::detail::GetLockstepStatus();
    const std::vector<sync::Divergence> divs = sync::Divergences();
    const Health h = ComputeHealth(role, peers, st, ls, divs);
    int open = 0;
    for (auto& d : divs) open += d.repaired ? 0 : 1;

    // Not in a session yet: how to get into one comes right after the status.
    const bool connectFirst = role == sync::Role::Solo && !ls.gameMultiplayer;
    DrawStatusCard(role, st, ls, h);
    w::CardGap();
    if (connectFirst) {
        DrawConnectionCard(s, role, ls);
        w::CardGap();
    }
    DrawPlayersCard(role, peers, st, ls);
    w::CardGap();
    DrawPolicyCard(s, role);
    w::CardGap();
    DrawStateCard(s);
    w::CardGap();
    DrawHygieneCard(s);
    w::CardGap();
    DrawWatchdogCard(role, st, peers, ls, divs, open);
    w::CardGap();
    DrawLogCard(s);
    if (!connectFirst) {
        w::CardGap();
        DrawConnectionCard(s, role, ls);
    }
    w::CardGap();
    DrawSettingsCard(s, role, ls);
}
} // namespace

void RegisterMultiplayerPage() {
    RegisterPage(Page{"multiplayer", "Multiplayer sync", "Multiplayer", "Every edit and modifier, identical on every PC",
                      &DrawMultiplayer, nullptr});
}
} // namespace sc::ui
