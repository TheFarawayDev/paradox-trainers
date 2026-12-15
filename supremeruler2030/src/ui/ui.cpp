// UI shell: main window (header strip with brand + status chips, sidebar navigation, scrolling
// content area), page registry, the always-on sync status pill and toasts. All metrics come from
// the layout tokens in ui.h (w::Px / ControlH / Gap / Radius).
#include "ui/ui.h"
#include "ui/unload.h"
#include "core/core.h"
#include "net/sync.h"
#include "render/overlay.h"
#include "imgui_internal.h"

#include <windows.h>
#include <algorithm>
#include <cmath>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace sc {
std::atomic<bool> g_unloadRequested{false};
}

namespace sc::ui {

// Page registration functions, implemented by the page modules (sidebar order).
void RegisterOverviewPage();
void RegisterCountriesPage();
void RegisterGovernmentPage();
void RegisterDiplomacyPage();
void RegisterMilitaryPage();
void RegisterTechPage();
void RegisterMapPage();
void RegisterCheatsPage();
void RegisterFieldsPage();
void RegisterMultiplayerPage();
void RegisterOffsetsPage();
void RegisterScannerPage();
void RegisterLogPage();
void RegisterSettingsPage();

// Internal hooks into other UI files.
namespace theme::detail { void ApplyPending(); }
namespace scanner { void Tick(); void Cancel(); void Shutdown(); }   // page_scanner.cpp

// Internal API exposed to the Tools pages (declared locally where used).
namespace detail {
void ResetLayout();
bool PillEnabled();
void SetPillEnabled(bool on);
void Navigate(const char* pageId);
std::string KeyName(int vk);
}

namespace {

constexpr float kToastLife = 4.0f;
constexpr float kToastFadeIn = 0.18f;
constexpr float kToastFadeOut = 0.5f;
constexpr size_t kMaxToasts = 8;
constexpr size_t kMaxVisibleToasts = 5;

float S(float v) { return v * theme::Scale(); }
ImVec4 Alpha(ImVec4 c, float a) { c.w *= a; return c; }
ImVec4 Mix(ImVec4 a, ImVec4 b, float t) {
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}
ImU32 Col(ImVec4 c) { return ImGui::GetColorU32(c); }
ImVec4 Chrome() { return ImVec4(0x11 / 255.0f, 0x14 / 255.0f, 0x18 / 255.0f, 1.0f); }   // header + sidebar
float FontPx(ImFont* f) { return f ? f->FontSize * ImGui::GetIO().FontGlobalScale : ImGui::GetFontSize(); }
ImFont* FontOr(ImFont* f) { return f ? f : ImGui::GetFont(); }
ImVec2 Add(ImVec2 a, ImVec2 b) { return ImVec2(a.x + b.x, a.y + b.y); }

// The Paradox mark: accent rounded square with two overlapping rings (same drawing as w::BrandMark).
void DrawBrand(ImDrawList* dl, ImVec2 p, float size) {
    p = ImVec2(std::round(p.x), std::round(p.y));
    dl->AddRectFilled(p, ImVec2(p.x + size, p.y + size), Col(theme::Accent()), std::round(size * 0.26f));
    const ImVec2 c(p.x + size * 0.5f, p.y + size * 0.5f);
    const float rr = size * 0.21f, d = size * 0.11f, th = std::max(1.5f, size * 0.09f);
    dl->AddCircle(ImVec2(c.x - d, c.y), rr, Col(theme::Bg()), 24, th);
    dl->AddCircle(ImVec2(c.x + d, c.y), rr, Col(theme::Bg()), 24, th);
}

// ------------------------------------------------------------------ state
struct ToastItem {
    uint64_t    id;
    ToastKind   kind;
    std::string text;
    float       elapsed;
};
std::mutex             g_toastMu;
std::vector<ToastItem> g_toasts;
uint64_t               g_toastSeq = 0;
uint64_t               g_toastHovered = 0;
uint64_t               g_toastDismiss = 0;

std::vector<Page> g_pages;
std::string       g_current;

// Shutdown handshake with the render thread (Dekker-style, seq_cst): Shutdown() raises g_stopReq,
// then waits until no Frame() is in progress; any later Frame() sees the flag and draws nothing.
// Not a mutex on purpose: a faulting frame (caught by the overlay's SEH guard) would never unlock it.
std::atomic<bool> g_stopReq{false};
std::atomic<bool> g_inFrame{false};

bool   g_layoutPending = true;
ImVec2 g_winPos(0, 0), g_winSize(0, 0);       // last frame
ImVec2 g_savedPos(-1, -1), g_savedSize(-1, -1);
ImVec2 g_moveDelta(0, 0);

bool   g_pillEnabled = true;
bool   g_pillLoaded = false;
bool   g_pillDragged = false;
bool   g_pillHovered = false;
ImVec2 g_pillPos(-1, -1);

struct StatusCache {
    double     at = -1.0;
    sync::Role role = sync::Role::Solo;
    std::vector<sync::Peer> peers;
    int        peersConnected = 0;
    bool       peerIncompatible = false;
    bool       desync = false;
    int        openDivergences = 0;
    sync::Stats stats;
    int        sigOk = 0, sigTotal = 0, sigRequiredFailed = 0;
    int        game = -1;   // -1 unknown, 0 menu, 1 in game
};
StatusCache g_st;

const Page* FindPage(const std::string& id) {
    for (const Page& p : g_pages)
        if (id == p.id) return &p;
    return nullptr;
}

bool PageAvailable(const Page& p) { return !p.available || p.available(); }

// ------------------------------------------------------------------ sidebar placement
// The shell decides where a page sits in the sidebar (group + order), whatever group the page file
// registers with, so page files never need to change when the navigation is reorganised. Page ids are
// stable (persisted as the last open page). Pages not listed keep their own group and go last.
struct Placement {
    const char* id;
    const char* group;
    bool        needsGame;   // greyed out until a scenario is loaded; shows the signature banner
};
// The groups are the categories every Paradox trainer uses, with the same names and in the same
// order (docs/platform/CHEAT_FILE.md: Player, Money and resources, Items and equipment, Units and
// vehicles, World, Game), then this menu's own tools. The player here is the nation.
constexpr Placement kPlacement[] = {
    {"overview", "Player", true},
    {"government", "Player", true},
    {"countries", "Money and resources", true},
    {"military", "Units and vehicles", true},
    {"tech", "Units and vehicles", true},
    {"diplomacy", "World", true},
    {"map", "World", true},
    {"cheats", "Game", true},
    {"multiplayer", "Game", false},
    {"fields", "Tools", true},
    {"offsets", "Tools", false},
    {"scanner", "Tools", false},
    {"log", "Tools", false},
    {"settings", "Tools", false},
};
constexpr int kPlacementCount = static_cast<int>(sizeof(kPlacement) / sizeof(kPlacement[0]));

int PlacementIndex(const char* id) {
    for (int i = 0; i < kPlacementCount; ++i)
        if (std::strcmp(kPlacement[i].id, id) == 0) return i;
    return -1;
}

// Pages that need a loaded scenario (the former "Game" group, wherever they sit now).
bool NeedsGame(const Page& p) {
    const int i = PlacementIndex(p.id);
    return i >= 0 ? kPlacement[i].needsGame : std::strcmp(p.group, "Game") == 0;
}

// ------------------------------------------------------------------ status
void RefreshStatus() {
    const double now = NowSeconds();
    if (g_st.at >= 0.0 && now - g_st.at < 0.25) return;
    g_st.at = now;

    g_st.role = sync::CurrentRole();
    g_st.stats = sync::GetStats();
    g_st.peers = sync::Peers();
    g_st.peersConnected = 0;
    g_st.peerIncompatible = false;
    bool peerOutOfSync = false;
    for (const sync::Peer& p : g_st.peers) {
        if (!p.connected) continue;
        ++g_st.peersConnected;
        if (!p.compatible) g_st.peerIncompatible = true;
        if (!p.inSync && g_st.stats.hashChecks > 0) peerOutOfSync = true;
    }
    g_st.openDivergences = 0;
    for (const sync::Divergence& d : sync::Divergences())
        if (!d.repaired) ++g_st.openDivergences;
    g_st.desync = g_st.role != sync::Role::Solo && (g_st.openDivergences > 0 || peerOutOfSync);

    g_st.sigOk = g_st.sigTotal = g_st.sigRequiredFailed = 0;
    for (const sigs::Sig& s : sigs::All()) {
        ++g_st.sigTotal;
        const bool ok = s.status == sigs::Status::Ok || s.status == sigs::Status::Manual;
        if (ok) ++g_st.sigOk;
        else if (s.required) ++g_st.sigRequiredFailed;
    }

    // The game module gates its first page (Overview) on "a scenario is loaded"; reuse that.
    g_st.game = -1;
    for (const Page& p : g_pages) {
        if (!NeedsGame(p)) continue;
        if (p.available) g_st.game = p.available() ? 1 : 0;
        break;
    }
}

// Sync state as short segments ("Host", "3 peers", "in sync"); the shell draws them separated by
// thin vertical dividers (no middle dots), tooltips join them with commas.
struct SyncLook {
    ImVec4                   color;
    std::vector<std::string> parts;
    std::string Joined() const {
        std::string out;
        for (const std::string& p : parts) {
            if (!out.empty()) out += ", ";
            out += p;
        }
        return out;
    }
};

SyncLook SyncState() {
    switch (g_st.role) {
    case sync::Role::Solo:
        return {theme::TextMuted(), {"Solo"}};
    case sync::Role::Host: {
        if (g_st.desync) return {theme::Bad(), {"Desync detected"}};
        if (g_st.peerIncompatible) return {theme::Warn(), {"Host", "version mismatch"}};
        if (g_st.stats.barrierActive) return {theme::Accent(), {"Host", "applying edit"}};
        if (g_st.peersConnected == 0) return {theme::Info(), {"Host", "waiting for players"}};
        char buf[48];
        std::snprintf(buf, sizeof(buf), "%d peer%s", g_st.peersConnected, g_st.peersConnected == 1 ? "" : "s");
        return {theme::Good(), {"Host", buf, "in sync"}};
    }
    case sync::Role::Client:
        if (g_st.desync) return {theme::Bad(), {"Desync detected"}};
        if (g_st.peersConnected == 0) return {theme::Warn(), {"Client", "connecting"}};
        if (g_st.peerIncompatible) return {theme::Warn(), {"Client", "version mismatch"}};
        if (g_st.stats.barrierActive) return {theme::Accent(), {"Client", "applying edit"}};
        return {theme::Good(), {"Client", "in sync"}};
    }
    return {theme::TextMuted(), {"Solo"}};
}

// Width / drawing of segment lists: first segment in 'first' colour, the rest in 'rest', with a
// 1px divider (GapSm() on each side) between segments.
float SegmentsWidth(ImFont* f, float px, const std::vector<std::string>& parts) {
    float wdt = 0.0f;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) wdt += w::GapSm() * 2.0f + 1.0f;
        wdt += f->CalcTextSizeA(px, FLT_MAX, 0.0f, parts[i].c_str()).x;
    }
    return std::round(wdt);
}

void DrawSegments(ImDrawList* dl, ImFont* f, float px, float x, float cy, const std::vector<std::string>& parts, ImVec4 first,
                  ImVec4 rest, float alpha = 1.0f) {
    const float ty = std::floor(cy - px * 0.5f);
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) {
            x += w::GapSm();
            const float dh = std::round(px * 0.45f);
            dl->AddLine(ImVec2(std::floor(x) + 0.5f, cy - dh), ImVec2(std::floor(x) + 0.5f, cy + dh), Col(Alpha(theme::Border(), alpha)), 1.0f);
            x += 1.0f + w::GapSm();
        }
        dl->AddText(f, px, ImVec2(std::round(x), ty), Col(Alpha(i == 0 ? first : rest, alpha)), parts[i].c_str());
        x += f->CalcTextSizeA(px, FLT_MAX, 0.0f, parts[i].c_str()).x;
    }
}

void SyncTooltipBody() {
    const SyncLook look = SyncState();
    ImGui::PushFont(theme::F().bodyBold);
    ImGui::TextUnformatted("Multiplayer sync");
    ImGui::PopFont();
    w::StatusDot(look.color);
    ImGui::SameLine();
    ImGui::TextUnformatted(look.Joined().c_str());
    if (g_st.role != sync::Role::Solo) {
        int shown = 0;
        for (const sync::Peer& p : g_st.peers) {
            if (++shown > 8) break;
            w::StatusDot(!p.connected ? theme::TextMuted() : !p.compatible ? theme::Warn() : p.inSync ? theme::Good() : theme::Bad(), 3.0f);
            ImGui::SameLine();
            ImGui::Text("%s", p.name.empty() ? "Unknown player" : p.name.c_str());
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Text, theme::TextMuted());
            if (!p.connected) ImGui::TextUnformatted("connecting");
            else if (!p.compatible) ImGui::Text("%s", p.incompatibleReason.c_str());
            else if (p.pingMs >= 0) ImGui::Text("%d ms", p.pingMs);
            else ImGui::TextUnformatted("connected");
            ImGui::PopStyleColor();
        }
        ImGui::PushStyleColor(ImGuiCol_Text, theme::TextMuted());
        ImGui::Text("Edits: %u committed, %u applied, %u failed", g_st.stats.committed, g_st.stats.applied, g_st.stats.failed);
        if (g_st.openDivergences > 0) ImGui::Text("%d open divergence%s", g_st.openDivergences, g_st.openDivergences == 1 ? "" : "s");
        ImGui::PopStyleColor();
    }
}

// ------------------------------------------------------------------ shell metrics
// Logical px on the 4px grid (see ui.h). Header and content share a 24px horizontal margin; the
// sidebar's nav items are inset 12px and their text / the group labels / the footer sit at 24px.
constexpr float kHeaderH = 56.0f;
constexpr float kSideW = 208.0f;
constexpr float kNavInset = 12.0f;      // nav item rect inset from the sidebar edges
constexpr float kNavText = 24.0f;       // text column of nav items, group labels and footer
constexpr float kNavItemGap = 2.0f;
// Compact nav rows: 14 pages in 6 groups; the list scrolls when the window is too short for them.
constexpr float kNavItemH = 28.0f;
constexpr float kNavGroupH = 18.0f;      // group label row
constexpr float kNavGroupGap = 6.0f;     // extra space above every group label but the first
constexpr float kEdge = 24.0f;          // header / content horizontal margin

bool g_contentScrollable = false;       // last frame: content taller than the view (shows the scrollbar grab)

// ------------------------------------------------------------------ header
// Chip: [dot  Label  value | value]  - ControlH tall, Radius corners, small font.
float ChipWidth(const char* label, const std::vector<std::string>& value) {
    ImFont* f = FontOr(theme::F().small);
    const float px = FontPx(f);
    return std::round(w::Px(12) * 2.0f + w::Px(8) + w::Px(8) + w::GapSm() + f->CalcTextSizeA(px, FLT_MAX, 0.0f, label).x +
                      SegmentsWidth(f, px, value));
}

bool Chip(const char* id, ImVec2 pos, float width, ImVec4 dot, const char* label, const std::vector<std::string>& value, bool clickable) {
    const float h = w::ControlH();
    ImGui::SetCursorScreenPos(pos);
    ImGui::InvisibleButton(id, ImVec2(width, h));
    const bool hov = clickable && ImGui::IsItemHovered();
    const bool clicked = clickable && ImGui::IsItemClicked(ImGuiMouseButton_Left);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 q(pos.x + width, pos.y + h);
    dl->AddRectFilled(pos, q, Col(hov ? theme::Surface2() : theme::Surface()), w::Radius());
    dl->AddRect(pos, q, Col(theme::Border()), w::Radius());
    ImFont* f = FontOr(theme::F().small);
    const float px = FontPx(f);
    const float dotR = w::Px(4) * 0.875f;
    const float cy = std::round(pos.y + h * 0.5f);
    float x = pos.x + w::Px(12);
    dl->AddCircleFilled(ImVec2(x + w::Px(4), cy), dotR, Col(dot));
    x += w::Px(8) + w::Px(8);
    dl->AddText(f, px, ImVec2(x, std::floor(cy - px * 0.5f)), Col(theme::TextMuted()), label);
    x += f->CalcTextSizeA(px, FLT_MAX, 0.0f, label).x + w::GapSm();
    DrawSegments(dl, f, px, x, cy, value, theme::Text(), theme::Text());
    if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    return clicked;
}

void DrawHeader(float hdrH) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
    const float rounding = ImGui::GetStyle().WindowRounding;
    dl->AddRectFilled(wp, ImVec2(wp.x + ws.x, wp.y + hdrH), Col(Chrome()), rounding, ImDrawFlags_RoundCornersTop);
    dl->AddLine(ImVec2(wp.x, wp.y + hdrH - 0.5f), ImVec2(wp.x + ws.x, wp.y + hdrH - 0.5f), Col(theme::Border()));

    // Whole header is the drag handle; chips and the close button sit on top of it.
    ImGui::SetCursorScreenPos(wp);
    ImGui::SetNextItemAllowOverlap();
    ImGui::InvisibleButton("##drag", ImVec2(ws.x, hdrH));
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f)) {
        const ImVec2 d = ImGui::GetIO().MouseDelta;
        g_moveDelta = Add(g_moveDelta, d);
    }

    // Brand: mark + "Paradox" + muted byline, baseline-aligned, vertically centred.
    ImFont* hf = FontOr(theme::F().heading);
    ImFont* sf = FontOr(theme::F().small);
    const float hpx = FontPx(hf), spx = FontPx(sf);
    const float edge = w::Px(kEdge);
    const float cy = std::round(wp.y + hdrH * 0.5f);
    const float mark = w::Px(20);
    float x = wp.x + edge;
    DrawBrand(dl, ImVec2(x, cy - mark * 0.5f), mark);
    x += mark + w::Px(10);
    const float ty = std::floor(cy - hpx * 0.5f);
    dl->AddText(hf, hpx, ImVec2(x, ty), Col(theme::Text()), kProductName);
    x += hf->CalcTextSizeA(hpx, FLT_MAX, 0.0f, kProductName).x + w::GapSm();
    const float baseline = ty + hf->Ascent * hpx / hf->FontSize;
    dl->AddText(sf, spx, ImVec2(x, std::round(baseline - sf->Ascent * spx / sf->FontSize)), Col(theme::TextMuted()), kProductByline);
    const float brandRight = x + sf->CalcTextSizeA(spx, FLT_MAX, 0.0f, kProductByline).x;

    // Right side, right-to-left: close button (ControlH square), then chips. Right edge = content edge.
    const float ch = w::ControlH();
    const float top = std::round(cy - ch * 0.5f);
    float right = wp.x + ws.x - edge;
    {
        const ImVec2 p(right - ch, top);
        ImGui::SetCursorScreenPos(p);
        if (ImGui::InvisibleButton("##close", ImVec2(ch, ch))) overlay::SetMenuVisible(false);
        const bool hov = ImGui::IsItemHovered();
        if (hov) {
            dl->AddRectFilled(p, ImVec2(p.x + ch, p.y + ch), Col(theme::Surface2()), w::Radius());
            ImGui::SetTooltip("Hide (%s)", detail::KeyName(overlay::ToggleKey()).c_str());
        }
        w::DrawIcon(dl, w::Icon::Close, ImVec2(p.x + ch * 0.5f, p.y + ch * 0.5f), Col(hov ? theme::Text() : theme::TextMuted()));
        right = p.x - w::GapSm();
    }
    const float minX = brandRight + edge;   // chips never overlap the brand; the leftmost chip drops first

    // Sync
    const SyncLook sl = SyncState();
    {
        const float cw = ChipWidth("Sync", sl.parts);
        if (right - cw >= minX) {
            right -= cw;
            if (Chip("##chip_sync", ImVec2(right, top), cw, sl.color, "Sync", sl.parts, true)) detail::Navigate("multiplayer");
            if (ImGui::IsItemHovered() && ImGui::BeginTooltip()) {
                SyncTooltipBody();
                ImGui::EndTooltip();
            }
            right -= w::GapSm();
        }
    }
    // Signatures
    {
        char val[48];
        ImVec4 dot = theme::Good();
        if (g_st.sigTotal == 0) {
            std::snprintf(val, sizeof(val), "not loaded");
            dot = theme::Bad();
        } else {
            std::snprintf(val, sizeof(val), "%d/%d ok", g_st.sigOk, g_st.sigTotal);
            if (g_st.sigRequiredFailed > 0) dot = theme::Bad();
            else if (g_st.sigOk < g_st.sigTotal) dot = theme::Warn();
        }
        const std::vector<std::string> parts{val};
        const float cw = ChipWidth("Signatures", parts);
        if (right - cw >= minX) {
            right -= cw;
            if (Chip("##chip_sigs", ImVec2(right, top), cw, dot, "Signatures", parts, true)) detail::Navigate("offsets");
            if (ImGui::IsItemHovered()) {
                if (g_st.sigRequiredFailed > 0)
                    ImGui::SetTooltip("%d required signature%s failed. Click to open Offsets.", g_st.sigRequiredFailed,
                                      g_st.sigRequiredFailed == 1 ? "" : "s");
                else
                    ImGui::SetTooltip("Click to open Offsets");
            }
            right -= w::GapSm();
        }
    }
    // Game
    {
        const std::vector<std::string> parts{g_st.game == 1 ? "In game" : g_st.game == 0 ? "Menu" : "Unknown"};
        const ImVec4 dot = g_st.game == 1 ? theme::Good() : theme::TextMuted();
        const float cw = ChipWidth("Game", parts);
        if (right - cw >= minX) Chip("##chip_game", ImVec2(right - cw, top), cw, dot, "Game", parts, false);
    }
}

// ------------------------------------------------------------------ sidebar
void DrawNav(float height) {
    const float itemH = w::Px(kNavItemH), inset = w::Px(kNavInset), textX = w::Px(kNavText);
    // Keep the open page visible when the list scrolls (short windows): once per page change.
    static std::string s_scrolledTo;
    const bool scrollToSel = s_scrolledTo != g_current;
    s_scrolledTo = g_current;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(w::GapSm(), w::Px(kNavItemGap)));
    ImGui::Dummy(ImVec2(0, w::Px(4)));
    const char* lastGroup = nullptr;
    ImFont* gf = FontOr(theme::F().small);
    const float gpx = FontPx(gf);
    const float groupH = w::Px(kNavGroupH);
    for (const Page& p : g_pages) {
        if (!lastGroup || std::strcmp(lastGroup, p.group) != 0) {
            if (lastGroup) w::VSpace(w::Px(kNavGroupGap));
            // Group label: small muted text in the shared text column.
            const ImVec2 lp = ImGui::GetCursorScreenPos();
            ImGui::Dummy(ImVec2(1.0f, groupH));
            dl->AddText(gf, gpx, ImVec2(ImGui::GetWindowPos().x + textX, std::floor(lp.y + (groupH - gpx) * 0.5f)),
                        Col(theme::TextMuted()), p.group);
            lastGroup = p.group;
        }
        const bool avail = PageAvailable(p);
        const bool sel = g_current == p.id;
        ImGui::PushID(p.id);
        ImGui::SetCursorPosX(inset);
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const float wdt = std::max(1.0f, ImGui::GetContentRegionAvail().x - inset);
        const bool pressed = ImGui::InvisibleButton("##nav", ImVec2(wdt, itemH));
        const bool hov = ImGui::IsItemHovered();
        if (sel && scrollToSel && !ImGui::IsItemVisible()) ImGui::SetScrollHereY(0.5f);
        const ImVec2 q(pos.x + wdt, pos.y + itemH);
        if (sel) {
            dl->AddRectFilled(pos, q, Col(theme::Surface2()), w::Radius());
            const float ih = w::Px(16);
            const float iy = std::round(pos.y + (itemH - ih) * 0.5f);
            dl->AddRectFilled(ImVec2(pos.x, iy), ImVec2(pos.x + w::Px(3), iy + ih), Col(theme::Accent()), w::Px(2));
        } else if (hov && avail) {
            dl->AddRectFilled(pos, q, Col(theme::Surface()), w::Radius());
        }
        ImFont* f = FontOr(sel ? theme::F().bodyBold : theme::F().body);
        const float px = FontPx(f);
        ImVec4 tc = sel ? theme::Text() : Mix(theme::Text(), theme::TextMuted(), 0.25f);
        if (!avail) tc = Alpha(theme::TextMuted(), 0.55f);
        dl->AddText(f, px, ImVec2(ImGui::GetWindowPos().x + textX, std::floor(pos.y + (itemH - px) * 0.5f)), Col(tc), p.title);
        if (hov && !avail) {
            ImGui::SetTooltip("%s", NeedsGame(p)
                                        ? "Load a scenario first. Game pages also need their signatures (Tools > Offsets)."
                                        : "Not available right now.");
        }
        if (pressed && avail) detail::Navigate(p.id);
        ImGui::PopID();
    }
    ImGui::PopStyleVar();
    ImGui::Dummy(ImVec2(1.0f, w::Px(4)));   // bottom breathing room when the list scrolls
    (void)height;
}

// Sidebar footer: product + byline, always pinned to the bottom of the sidebar (the nav list above
// it scrolls when the window is short). Text sits in the shared kNavText column.
float SidebarFooterH() {
    ImFont* f = FontOr(theme::F().small);
    const float px = FontPx(f);
    return std::round(w::Px(16) + px * 2.0f + w::Px(4) + w::Px(16));   // top gap + 2 lines + line gap + bottom margin
}

void DrawSidebarFooter(ImVec2 pos, float width) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* f = FontOr(theme::F().small);
    const float px = FontPx(f);
    const float inset = w::Px(kNavInset), textX = w::Px(kNavText);
    dl->AddLine(ImVec2(pos.x + inset, pos.y + 0.5f), ImVec2(pos.x + width - inset, pos.y + 0.5f), Col(theme::Border()));
    char ver[48];
    std::snprintf(ver, sizeof(ver), "%s %s", kProductName, kProductVersion);
    const float ly = std::round(pos.y + w::Px(16));
    dl->AddText(f, px, ImVec2(pos.x + textX, ly), Col(Mix(theme::Text(), theme::TextMuted(), 0.2f)), ver);
    dl->AddText(f, px, ImVec2(pos.x + textX, std::round(ly + px + w::Px(4))), Col(theme::TextMuted()), kProductByline);
}

// ------------------------------------------------------------------ content
void DrawSigBanner() {
    const ImVec4 warn = theme::Warn();
    ImGui::PushStyleColor(ImGuiCol_ChildBg, Alpha(warn, 0.08f));
    ImGui::PushStyleColor(ImGuiCol_Border, Alpha(warn, 0.35f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(w::Pad(), w::Px(8)));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, w::Radius());
    const bool vis = ImGui::BeginChild("##sigbanner", ImVec2(0, 0),
                                       ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding,
                                       ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    if (vis) {
        const float btnW = w::ButtonW("Open Offsets");
        ImGui::AlignTextToFramePadding();
        w::StatusDot(warn);
        ImGui::SameLine(0.0f, w::GapSm());
        ImGui::Text("%d required signature%s did not resolve. Related features stay off until fixed.", g_st.sigRequiredFailed,
                    g_st.sigRequiredFailed == 1 ? "" : "s");
        ImGui::SameLine(0.0f, w::GapSm());
        w::AlignRight(btnW);
        if (w::SecondaryButton("Open Offsets")) detail::Navigate("offsets");
    }
    ImGui::EndChild();
    w::VSpace(w::Gap());
}

void DrawContent() {
    const Page* page = FindPage(g_current);
    if (!page) {
        for (const Page& p : g_pages)
            if (PageAvailable(p)) { page = &p; break; }
        if (!page && !g_pages.empty()) page = &g_pages.front();
        if (page) g_current = page->id;
    }
    if (!page) {
        w::EmptyState("No pages registered", "Paradox did not register any pages. Check the log file.");
        return;
    }
    if (NeedsGame(*page) && g_st.sigRequiredFailed > 0) DrawSigBanner();
    w::PageHeader(page->title, page->subtitle);
    if (!PageAvailable(*page)) {
        w::EmptyState("Not available yet",
                      "This page unlocks once a scenario is loaded and the signatures it needs resolve. "
                      "If it stays locked, open Tools > Offsets.");
        return;
    }
    ImGui::PushID(page->id);
    if (page->draw) page->draw();
    ImGui::PopID();
}

// ------------------------------------------------------------------ main window
void DrawMainWindow() {
    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 disp = io.DisplaySize;
    if (disp.x < 64.0f || disp.y < 64.0f) return;
    const float s = theme::Scale();
    const ImVec2 minSize(std::min(760.0f * s, disp.x), std::min(480.0f * s, disp.y));
    ImGui::SetNextWindowSizeConstraints(minSize, ImVec2(FLT_MAX, FLT_MAX));

    if (g_layoutPending) {
        ImVec2 size(cfg::GetFloat("ui.w", -1.0f), cfg::GetFloat("ui.h", -1.0f));
        if (size.x <= 0.0f || size.y <= 0.0f) size = ImVec2(1040.0f * s, 680.0f * s);
        size.x = std::clamp(size.x, minSize.x, std::max(minSize.x, disp.x - 16.0f));
        size.y = std::clamp(size.y, minSize.y, std::max(minSize.y, disp.y - 16.0f));
        ImVec2 pos(cfg::GetFloat("ui.x", -1.0f), cfg::GetFloat("ui.y", -1.0f));
        if (pos.x < 0.0f || pos.y < 0.0f) pos = ImVec2((disp.x - size.x) * 0.5f, (disp.y - size.y) * 0.5f);
        pos.x = std::clamp(pos.x, 0.0f, std::max(0.0f, disp.x - size.x));
        pos.y = std::clamp(pos.y, 0.0f, std::max(0.0f, disp.y - size.y));
        ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
        ImGui::SetNextWindowSize(size, ImGuiCond_Always);
        g_savedPos = pos;
        g_savedSize = size;
        g_layoutPending = false;
        g_moveDelta = ImVec2(0, 0);
    } else if (g_moveDelta.x != 0.0f || g_moveDelta.y != 0.0f) {
        ImVec2 p = Add(g_winPos, g_moveDelta);
        p.x = std::clamp(p.x, -g_winSize.x + 80.0f, disp.x - 80.0f);
        p.y = std::clamp(p.y, 0.0f, disp.y - 40.0f);
        ImGui::SetNextWindowPos(p, ImGuiCond_Always);
        g_moveDelta = ImVec2(0, 0);
    }

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, w::Radius());
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar |
                                   ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;
    const bool open = ImGui::Begin("Paradox##sc_main", nullptr, flags);
    ImGui::PopStyleVar(3);
    if (open) {
        const ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
        const float hdrH = w::Px(kHeaderH);
        const float sideW = w::Px(kSideW);
        DrawHeader(hdrH);

        // Sidebar background (chrome) + hairline divider.
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(ImVec2(wp.x, wp.y + hdrH), ImVec2(wp.x + sideW, wp.y + ws.y), Col(Chrome()),
                          ImGui::GetStyle().WindowRounding, ImDrawFlags_RoundCornersBottomLeft);
        dl->AddLine(ImVec2(wp.x + sideW - 0.5f, wp.y + hdrH), ImVec2(wp.x + sideW - 0.5f, wp.y + ws.y), Col(theme::Border()));

        const float bodyH = std::max(1.0f, ws.y - hdrH - 1.0f);
        ImGui::SetCursorPos(ImVec2(0, hdrH));
        // The sidebar scrolls (thin bar) only when the window is too short for every page.
        ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, w::Px(6));
        const float footH = std::min(SidebarFooterH(), bodyH * 0.5f);
        const float navH = std::max(1.0f, bodyH - footH);
        if (ImGui::BeginChild("##nav", ImVec2(sideW - 1.0f, navH), ImGuiChildFlags_None)) DrawNav(navH);
        ImGui::EndChild();
        ImGui::PopStyleVar();
        DrawSidebarFooter(ImVec2(wp.x, wp.y + hdrH + navH), sideW - 1.0f);

        // Content: 24px visual margin on both sides. The vertical scrollbar column is always reserved
        // (its grab is hidden while nothing scrolls) so card edges never move or touch the scrollbar:
        // left = 12 padding + 12 indent, right = 12 padding + 12 scrollbar.
        ImGui::SetCursorPos(ImVec2(sideW, hdrH));
        const float edge = w::Px(kEdge);
        const float sb = ImGui::GetStyle().ScrollbarSize;
        const float padX = std::max(0.0f, edge - sb);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padX, edge));
        const bool hideGrab = !g_contentScrollable;
        if (hideGrab) {
            ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, ImVec4(0, 0, 0, 0));
        }
        const bool contentOpen = ImGui::BeginChild("##content", ImVec2(std::max(1.0f, ws.x - sideW - 1.0f), bodyH),
                                                   ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_AlwaysVerticalScrollbar);
        if (hideGrab) ImGui::PopStyleColor(3);
        ImGui::PopStyleVar();
        if (contentOpen) {
            const float indent = std::max(0.0f, edge - padX);
            if (indent > 0.0f) ImGui::Indent(indent);
            DrawContent();
            if (indent > 0.0f) ImGui::Unindent(indent);
        }
        g_contentScrollable = ImGui::GetScrollMaxY() > 0.0f;
        ImGui::EndChild();
    }
    g_winPos = ImGui::GetWindowPos();
    g_winSize = ImGui::GetWindowSize();
    ImGui::End();

    // Persist position/size once the user lets go of the mouse.
    const bool changed = g_winPos.x != g_savedPos.x || g_winPos.y != g_savedPos.y || g_winSize.x != g_savedSize.x ||
                         g_winSize.y != g_savedSize.y;
    if (changed && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        g_savedPos = g_winPos;
        g_savedSize = g_winSize;
        cfg::SetFloat("ui.x", g_winPos.x);
        cfg::SetFloat("ui.y", g_winPos.y);
        cfg::SetFloat("ui.w", g_winSize.x);
        cfg::SetFloat("ui.h", g_winSize.y);
        cfg::Save();
    }
}

// ------------------------------------------------------------------ status pill
// [dot  Paradox | Host | 3 peers | in sync  [Insert]] - ControlH tall, kScreenMargin from the corner.
void DrawPill() {
    if (!g_pillEnabled) return;
    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 disp = io.DisplaySize;
    if (disp.x < 64.0f || disp.y < 64.0f) return;
    if (!g_pillLoaded) {
        g_pillPos = ImVec2(cfg::GetFloat("ui.pill_x", -1.0f), cfg::GetFloat("ui.pill_y", -1.0f));
        g_pillLoaded = true;
    }

    const SyncLook look = SyncState();
    std::vector<std::string> parts{kProductName};
    parts.insert(parts.end(), look.parts.begin(), look.parts.end());
    const std::string key = detail::KeyName(overlay::ToggleKey());
    ImFont* f = FontOr(theme::F().small);
    const float px = FontPx(f);
    const float h = w::ControlH(), padX = w::Px(12), dotR = w::Px(4) * 0.875f;
    const float segW = SegmentsWidth(f, px, parts);
    const float keyPad = w::Px(6);
    const float keyW = std::round(f->CalcTextSizeA(px, FLT_MAX, 0.0f, key.c_str()).x + keyPad * 2.0f);
    const float keyH = w::Px(20);
    const float keyInset = std::round((h - keyH) * 0.5f);   // key cap sits as far from the pill's right edge as from top/bottom
    const float width = std::round(padX + w::Px(8) + w::GapSm() + segW + w::Px(12) + keyW + keyInset);
    const float margin = w::Px(w::tok::kScreenMargin);

    ImVec2 pos = g_pillPos;
    if (pos.x < 0.0f || pos.y < 0.0f) pos = ImVec2(disp.x - width - margin, margin);
    pos.x = std::clamp(pos.x, 0.0f, std::max(0.0f, disp.x - width));
    pos.y = std::clamp(pos.y, 0.0f, std::max(0.0f, disp.y - h));

    ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(width, h), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, h * 0.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1, 1));
    // While the menu is hidden the overlay feeds ImGui mouse moves but no clicks: no click affordance then.
    const bool menuVisible = overlay::MenuVisible();
    ImGui::PushStyleColor(ImGuiCol_WindowBg, Alpha(g_pillHovered && menuVisible ? theme::Surface2() : theme::Surface(), 0.94f));
    ImGui::PushStyleColor(ImGuiCol_Border, g_st.desync ? Alpha(theme::Bad(), 0.6f) : theme::Border());
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove |
                                   ImGuiWindowFlags_NoScrollWithMouse;
    const bool open = ImGui::Begin("##sc_pill", nullptr, flags);
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(4);
    if (open) {
        ImGui::SetCursorScreenPos(pos);
        ImGui::InvisibleButton("##pill", ImVec2(width, h));
        g_pillHovered = ImGui::IsItemHovered();
        if (ImGui::IsItemActivated()) g_pillDragged = false;
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, S(3))) {
            g_pillDragged = true;
            g_pillPos = Add(pos, io.MouseDelta);
        }
        if (ImGui::IsItemDeactivated()) {
            if (!g_pillDragged) {
                overlay::SetMenuVisible(!menuVisible);
            } else {
                cfg::SetFloat("ui.pill_x", g_pillPos.x);
                cfg::SetFloat("ui.pill_y", g_pillPos.y);
                cfg::Save();
            }
        }

        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float cy = std::round(pos.y + h * 0.5f);
        float x = pos.x + padX;
        dl->AddCircleFilled(ImVec2(x + w::Px(4), cy), dotR, Col(look.color));
        x += w::Px(8) + w::GapSm();
        DrawSegments(dl, f, px, x, cy, parts, theme::TextMuted(), theme::Text());
        x += segW + w::Px(12);
        // Key cap with the toggle key.
        const ImVec2 k0(x, cy - keyH * 0.5f), k1(x + keyW, cy + keyH * 0.5f);
        dl->AddRect(k0, k1, Col(theme::Border()), w::RadiusSm());
        dl->AddText(f, px, ImVec2(x + keyPad, std::floor(cy - px * 0.5f)), Col(theme::TextMuted()), key.c_str());

        if (g_pillHovered && !ImGui::IsItemActive() && ImGui::BeginTooltip()) {
            SyncTooltipBody();
            ImGui::PushFont(theme::F().small);
            ImGui::PushStyleColor(ImGuiCol_Text, theme::TextMuted());
            if (menuVisible) ImGui::TextUnformatted("Click to hide Paradox, drag to move");
            else ImGui::Text("Press %s to open Paradox", key.c_str());
            ImGui::PopStyleColor();
            ImGui::PopFont();
            ImGui::EndTooltip();
        }
    }
    ImGui::End();
}

// ------------------------------------------------------------------ toasts
ImVec4 ToastColor(ToastKind k) {
    switch (k) {
    case ToastKind::Success: return theme::Good();
    case ToastKind::Warning: return theme::Warn();
    case ToastKind::Error: return theme::Bad();
    case ToastKind::Info: break;
    }
    return theme::Info();
}

w::Icon ToastIcon(ToastKind k) {
    switch (k) {
    case ToastKind::Success: return w::Icon::Check;
    case ToastKind::Warning: return w::Icon::Alert;
    case ToastKind::Error: return w::Icon::Close;
    case ToastKind::Info: break;
    }
    return w::Icon::Info;
}

// Bottom-right stack, kScreenMargin from the screen edges, GapSm() apart: [icon  text], 12px padding.
void DrawToasts() {
    ImGuiIO& io = ImGui::GetIO();
    std::vector<ToastItem> list;
    {
        std::lock_guard<std::mutex> lk(g_toastMu);
        for (ToastItem& t : g_toasts) {
            // Hover holds a toast fully visible; it still fades in first (pausing at 0 left it invisible).
            if (t.id == g_toastHovered && t.elapsed >= kToastFadeIn) t.elapsed = std::min(t.elapsed, kToastLife - kToastFadeOut);
            else t.elapsed += io.DeltaTime;
        }
        g_toasts.erase(std::remove_if(g_toasts.begin(), g_toasts.end(),
                                      [](const ToastItem& t) { return t.elapsed >= kToastLife || t.id == g_toastDismiss; }),
                       g_toasts.end());
        list = g_toasts;
    }
    g_toastHovered = 0;
    if (list.empty()) return;

    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImFont* f = FontOr(theme::F().body);
    const float px = FontPx(f);
    const float margin = w::Px(w::tok::kScreenMargin);
    const float wdt = w::Px(360), pad = w::Px(12), iconD = w::Px(20);
    float y = io.DisplaySize.y - margin;
    const float right = io.DisplaySize.x - margin;
    size_t shown = 0;
    for (auto it = list.rbegin(); it != list.rend() && shown < kMaxVisibleToasts; ++it, ++shown) {
        const ToastItem& t = *it;
        const float in = std::min(1.0f, t.elapsed / kToastFadeIn);
        const float out = std::min(1.0f, (kToastLife - t.elapsed) / kToastFadeOut);
        const float a = std::clamp(std::min(in, out), 0.0f, 1.0f);
        const float slide = std::round((1.0f - in) * (1.0f - in) * w::Px(24));
        const float textX = pad + iconD + w::Px(12);
        const float wrapW = wdt - textX - pad;
        const ImVec2 ts = f->CalcTextSizeA(px, FLT_MAX, wrapW, t.text.c_str());
        const float h = std::round(std::max(ts.y, iconD) + pad * 2.0f);
        const ImVec2 p0(right - wdt + slide, y - h), p1(right + slide, y);
        // An invisible window per slot makes ImGui capture the mouse over the toast, so a dismiss click
        // is not also delivered to the game or to the window underneath. Kept at the front of the z-order.
        char wid[24];
        std::snprintf(wid, sizeof(wid), "##sc_toast%zu", shown);
        ImGui::SetNextWindowPos(p0, ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(p1.x - p0.x, p1.y - p0.y), ImGuiCond_Always);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1, 1));
        ImGui::Begin(wid, nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar(3);
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        const bool hov = ImGui::IsWindowHovered();
        ImGui::End();
        if (hov) {
            g_toastHovered = t.id;
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) g_toastDismiss = t.id;
        }
        const float r = w::Radius();
        const ImVec4 kc = ToastColor(t.kind);
        dl->AddRectFilled(ImVec2(p0.x, p0.y + w::Px(2)), ImVec2(p1.x, p1.y + w::Px(2)), ImGui::GetColorU32(ImVec4(0, 0, 0, 0.30f * a)), r);
        dl->AddRectFilled(p0, p1, ImGui::GetColorU32(Alpha(Mix(theme::Surface(), theme::Surface2(), 0.5f), 0.98f * a)), r);
        dl->AddRect(p0, p1, ImGui::GetColorU32(Alpha(hov ? Mix(theme::Border(), ImVec4(1, 1, 1, 1), 0.08f) : theme::Border(), a)), r);
        // Icon: filled circle in the kind colour, glyph in the background colour, centred on the first line.
        const float firstCy = std::round(p0.y + pad + std::max(px, iconD) * 0.5f);
        const ImVec2 ic(p0.x + pad + iconD * 0.5f, firstCy);
        dl->AddCircleFilled(ic, iconD * 0.5f, ImGui::GetColorU32(Alpha(kc, a)));
        w::DrawIcon(dl, ToastIcon(t.kind), ic, ImGui::GetColorU32(Alpha(theme::Bg(), a)), iconD * 0.8f);
        const float ty = ts.y <= iconD ? std::floor(firstCy - ts.y * 0.5f) : p0.y + pad;
        dl->AddText(f, px, ImVec2(p0.x + textX, ty), ImGui::GetColorU32(Alpha(theme::Text(), a)), t.text.c_str(), nullptr, wrapW);
        y -= h + w::GapSm();
    }
}

} // namespace

// ------------------------------------------------------------------ internal API
namespace detail {
void ResetLayout() {
    cfg::SetFloat("ui.x", -1.0f);
    cfg::SetFloat("ui.y", -1.0f);
    cfg::SetFloat("ui.w", -1.0f);
    cfg::SetFloat("ui.h", -1.0f);
    cfg::SetFloat("ui.pill_x", -1.0f);
    cfg::SetFloat("ui.pill_y", -1.0f);
    cfg::Save();
    g_pillPos = ImVec2(-1, -1);
    g_layoutPending = true;
}
bool PillEnabled() { return g_pillEnabled; }
void SetPillEnabled(bool on) {
    g_pillEnabled = on;
    cfg::SetBool("ui.pill", on);
    cfg::Save();
}
void Navigate(const char* pageId) {
    if (!pageId || g_current == pageId) return;
    if (!FindPage(pageId)) return;
    g_current = pageId;
    cfg::SetStr("ui.page", g_current);
    cfg::Save();
}
std::string KeyName(int vk) {
    static int s_vk = -1;
    static std::string s_name;
    if (vk == s_vk) return s_name;
    std::string name;
    switch (vk) {
    case VK_LBUTTON: name = "Mouse 1"; break;
    case VK_RBUTTON: name = "Mouse 2"; break;
    case VK_MBUTTON: name = "Mouse 3"; break;
    case VK_XBUTTON1: name = "Mouse 4"; break;
    case VK_XBUTTON2: name = "Mouse 5"; break;
    default: {
        UINT sc = MapVirtualKeyW(static_cast<UINT>(vk), MAPVK_VK_TO_VSC);
        switch (vk) {   // extended keys share scan codes with the numpad
        case VK_INSERT: case VK_DELETE: case VK_HOME: case VK_END: case VK_PRIOR: case VK_NEXT:
        case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN: case VK_DIVIDE: case VK_NUMLOCK:
        case VK_RCONTROL: case VK_RMENU: case VK_LWIN: case VK_RWIN: case VK_APPS:
            sc |= 0x100;
            break;
        default: break;
        }
        wchar_t buf[64] = {};
        const int n = sc ? GetKeyNameTextW(static_cast<LONG>(sc << 16), buf, 64) : 0;
        if (n > 0) {
            name = Utf8(std::wstring_view(buf, static_cast<size_t>(n)));
        } else {
            char tmp[24];
            std::snprintf(tmp, sizeof(tmp), "Key 0x%02X", vk & 0xFF);
            name = tmp;
        }
    }
    }
    s_vk = vk;
    s_name = name;
    return name;
}
} // namespace detail

// ------------------------------------------------------------------ public API
void RegisterPage(const Page& p) {
    if (!p.id || !p.title || !p.group) return;
    Page placed = p;
    if (const int i = PlacementIndex(p.id); i >= 0) placed.group = kPlacement[i].group;
    for (Page& existing : g_pages) {
        if (std::strcmp(existing.id, p.id) == 0) {
            existing = placed;   // re-registration replaces (e.g. stub pages superseded later)
            return;
        }
    }
    // Keep the sidebar order of kPlacement: insert before the first page that comes later.
    const int order = PlacementIndex(p.id);
    auto rank = [](const Page& q) {
        const int i = PlacementIndex(q.id);
        return i >= 0 ? i : kPlacementCount;
    };
    auto it = g_pages.begin();
    if (order >= 0)
        while (it != g_pages.end() && rank(*it) <= order) ++it;
    else
        it = g_pages.end();
    g_pages.insert(it, placed);
}

// Sidebar: Nation (Overview, Countries, Government, Diplomacy), Forces (Military, Technology),
// World (Map, Cheats), Multiplayer (Multiplayer sync), Tools (Fields, Offsets, Memory scanner, Log,
// Settings). The order below matches kPlacement; RegisterPage keeps that order regardless.
void RegisterAllPages() {
    RegisterOverviewPage();
    RegisterCountriesPage();
    RegisterGovernmentPage();
    RegisterDiplomacyPage();
    RegisterMilitaryPage();
    RegisterTechPage();
    RegisterMapPage();
    RegisterCheatsPage();
    RegisterMultiplayerPage();
    RegisterFieldsPage();
    RegisterOffsetsPage();
    RegisterScannerPage();
    RegisterLogPage();
    RegisterSettingsPage();
}

void Init() {
    theme::Setup(overlay::DpiScale());
    g_pages.clear();
    RegisterAllPages();
    g_current = cfg::GetStr("ui.page", "overview");
    g_pillEnabled = cfg::GetBool("ui.pill", true);
    g_pillLoaded = false;
    g_layoutPending = true;
    g_st.at = -1.0;
    g_stopReq.store(false);
    SC_INFO("ui", "ui ready, %zu pages", g_pages.size());
}

void Frame() {
    g_inFrame.store(true);
    if (g_stopReq.load()) {
        g_inFrame.store(false);
        return;
    }
    if (g_unloadRequested.load(std::memory_order_relaxed)) scanner::Cancel();
    theme::detail::ApplyPending();
    RefreshStatus();
    scanner::Tick();
    if (overlay::MenuVisible()) DrawMainWindow();
    DrawPill();
    DrawToasts();
    g_inFrame.store(false);
}

void Shutdown() {
    // Stop the render thread from touching UI state first; the scanner state is freed below.
    // The wait is bounded: a frame that faulted leaves g_inFrame set until the next frame clears it.
    g_stopReq.store(true);
    const double t0 = NowSeconds();
    while (g_inFrame.load() && NowSeconds() - t0 < 2.0) Sleep(1);
    scanner::Shutdown();
}

void Toast(ToastKind kind, const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    const log::Level lvl = kind == ToastKind::Error ? log::Level::Error : kind == ToastKind::Warning ? log::Level::Warn : log::Level::Info;
    log::Write(lvl, "ui", "%s", buf);
    std::lock_guard<std::mutex> lk(g_toastMu);
    g_toasts.push_back(ToastItem{++g_toastSeq, kind, buf, 0.0f});
    if (g_toasts.size() > kMaxToasts) g_toasts.erase(g_toasts.begin(), g_toasts.begin() + static_cast<ptrdiff_t>(g_toasts.size() - kMaxToasts));
}

} // namespace sc::ui
