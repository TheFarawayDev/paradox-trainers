// Tools > Settings: menu key, interface scale, status pill, layout reset, about, unload.
// Built on the widget kit (docs/UI_KIT.md): one card per topic, form rows with a shared label column.
#include "ui/ui.h"
#include "ui/unload.h"
#include "core/core.h"
#include "render/overlay.h"
#include "imgui_internal.h"

#include <windows.h>
#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>

#pragma comment(lib, "shell32.lib")

namespace sc::ui {

// Internal API (ui.cpp / theme.cpp).
namespace detail {
void ResetLayout();
bool PillEnabled();
void SetPillEnabled(bool on);
std::string KeyName(int vk);
}
namespace theme::detail {
void  RequestUserScale(float s);
float UserScale();
}

namespace {

constexpr const char* kProjectSite = "https://github.com/TheFarawayDev/paradox-trainers";

ImU32 Col(ImVec4 c) { return ImGui::GetColorU32(c); }
ImVec4 Alpha(ImVec4 c, float a) { c.w *= a; return c; }

// ------------------------------------------------------------------ menu key capture
struct KeyCapture {
    bool   active = false;
    bool   prevDown[256] = {};
    double started = 0.0;
};

KeyCapture& Cap() {
    static KeyCapture c;
    return c;
}

bool IsDown(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

// Keys that make no sense as a toggle: mouse buttons, bare modifiers, Windows keys.
bool Bindable(int vk) {
    switch (vk) {
    case VK_LBUTTON: case VK_RBUTTON: case VK_MBUTTON: case VK_XBUTTON1: case VK_XBUTTON2: case VK_CANCEL:
    case VK_SHIFT: case VK_CONTROL: case VK_MENU: case VK_LSHIFT: case VK_RSHIFT: case VK_LCONTROL:
    case VK_RCONTROL: case VK_LMENU: case VK_RMENU: case VK_LWIN: case VK_RWIN: case VK_ESCAPE:
        return false;
    default:
        return vk >= 0x08 && vk <= 0xFE;
    }
}

void StartCapture() {
    KeyCapture& c = Cap();
    c.active = true;
    c.started = NowSeconds();
    for (int vk = 0; vk < 256; ++vk) c.prevDown[vk] = IsDown(vk);
}

void PollCapture() {
    KeyCapture& c = Cap();
    if (!c.active) return;
    if (NowSeconds() - c.started > 10.0) {
        c.active = false;
        return;
    }
    for (int vk = 1; vk < 256; ++vk) {
        const bool down = IsDown(vk);
        const bool pressed = down && !c.prevDown[vk];
        c.prevDown[vk] = down;
        if (!pressed) continue;
        if (vk == VK_ESCAPE) {
            c.active = false;
            return;
        }
        if (!Bindable(vk)) continue;
        overlay::SetToggleKey(vk);
        cfg::SetInt("ui.toggle_key", vk);
        cfg::Save();
        c.active = false;
        Toast(ToastKind::Success, "Menu key set to %s", detail::KeyName(vk).c_str());
        return;
    }
}

std::string FormatBuild(uint32_t ts) {
    if (ts == 0) return "unknown";
    const std::time_t t = static_cast<std::time_t>(ts);
    std::tm tmv{};
    if (gmtime_s(&tmv, &t) != 0) return "unknown";
    char buf[64];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M UTC", &tmv);
    return buf;
}

// Compile time of this build as "2026-12-12 21:44" (__DATE__ is "Dec 12 2026", day space padded).
std::string FormatCompiled() {
    static const char* kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    const char* d = __DATE__;
    const char* t = __TIME__;
    int month = 0;
    for (int i = 0; i < 12; ++i)
        if (std::strncmp(d, kMonths[i], 3) == 0) month = i + 1;
    const int day = std::atoi(d + 4), year = std::atoi(d + 7);
    char buf[32];
    if (month == 0 || day == 0 || year == 0) std::snprintf(buf, sizeof(buf), "%s %.5s", d, t);
    else std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %.5s", year, month, day, t);
    return buf;
}

// ------------------------------------------------------------------ text fitting
float TextW(ImFont* f, const char* b, const char* e = nullptr) {
    return f->CalcTextSizeA(f->FontSize * ImGui::GetIO().FontGlobalScale, FLT_MAX, 0.0f, b, e).x;
}

// The font's own ellipsis glyph (the same one the kit and ImGui use), as UTF-8.
std::string Ellipsis(ImFont* f) {
    if (f->EllipsisCharCount == 1 && f->EllipsisChar) {
        char buf[5] = {};
        ImTextCharToUtf8(buf, f->EllipsisChar);
        return buf;
    }
    return "...";
}

bool IsCont(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }

// Shortens text to maxW as "head...tail" (paths: the file name at the end matters most).
std::string FitMiddle(ImFont* f, const std::string& s, float maxW) {
    if (maxW <= 0.0f || TextW(f, s.c_str()) <= maxW) return s;
    const std::string ell = Ellipsis(f);
    const float budget = maxW - TextW(f, ell.c_str());
    const size_t len = s.size();
    size_t head = 0, tail = 0;
    bool growTail = true;
    for (int guard = 0; guard < 4096 && head + tail < len; ++guard, growTail = !growTail) {
        size_t nh = head, nt = tail;
        if (growTail) {
            do ++nt; while (nt < len - head && IsCont(s[len - nt]));
        } else {
            do ++nh; while (nh < len - tail && IsCont(s[nh]));
        }
        if (TextW(f, s.c_str(), s.c_str() + nh) + TextW(f, s.c_str() + len - nt, s.c_str() + len) > budget) break;
        head = nh;
        tail = nt;
    }
    return s.substr(0, head) + ell + s.substr(len - tail);
}

// Read-only "label  value" row on the form label column. Long values are shortened in the middle
// and stop one gap short of the card edge; hover shows the full value, a click copies it.
void InfoRow(const char* key, const std::string& value, ImVec4 color = ImVec4(0, 0, 0, 0)) {
    ImFont* kf = theme::F().body ? theme::F().body : ImGui::GetFont();
    ImFont* vf = theme::F().mono ? theme::F().mono : ImGui::GetFont();
    const float gs = ImGui::GetIO().FontGlobalScale;
    const float kpx = kf->FontSize * gs, vpx = vf->FontSize * gs;
    const float rowH = w::Px(w::tok::kSpace6);
    const float availW = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float keyW = std::min(w::LabelW(), std::floor(availW * 0.4f));
    const float valueW = std::max(0.0f, availW - keyW - w::Gap());

    ImGui::PushID(key);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##row", ImVec2(availW, rowH));
    const bool hov = ImGui::IsItemHovered();
    const bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
    ImGui::PopID();
    w::VSpace(w::Px(w::tok::kSpace1));

    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (hov) dl->AddRectFilled(p, ImVec2(p.x + availW, p.y + rowH), Col(Alpha(theme::Surface2(), 0.8f)), w::RadiusSm());
    const float ky = std::floor(p.y + (rowH - kpx) * 0.5f);
    dl->AddText(kf, kpx, ImVec2(p.x, ky), Col(theme::TextMuted()), key);
    const std::string shown = FitMiddle(vf, value, valueW);
    const float vy = std::round(ky + kf->Ascent * kpx / kf->FontSize - vf->Ascent * vpx / vf->FontSize);
    dl->AddText(vf, vpx, ImVec2(p.x + keyW, vy), Col(color.w > 0.0f ? color : theme::Text()), shown.c_str());
    if (hov) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (shown != value) ImGui::SetTooltip("%s\nClick to copy", value.c_str());
        else ImGui::SetTooltip("Click to copy");
    }
    if (clicked) {
        ImGui::SetClipboardText(value.c_str());
        Toast(ToastKind::Info, "Copied %s", key);
    }
}

// Body-size muted paragraph that wraps at the card edge.
void Paragraph(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, theme::TextMuted());
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

// Key cap: a raised box with the key name, ControlH tall, natural width.
void KeyCap(const char* text, ImVec4 color) {
    ImFont* f = theme::F().mono ? theme::F().mono : ImGui::GetFont();
    const float px = f->FontSize * ImGui::GetIO().FontGlobalScale;
    const float tw = TextW(f, text);
    const float h = w::ControlH();
    const float wdt = std::max(w::Px(w::tok::kSpace8) * 2.0f, std::round(tw + w::Px(w::tok::kSpace4) * 2.0f));
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##keycap", ImVec2(wdt, h));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 q(p.x + wdt, p.y + h);
    dl->AddRectFilled(p, q, Col(theme::Surface2()), w::Radius());
    dl->AddRect(p, q, Col(theme::Border()), w::Radius());
    dl->AddLine(ImVec2(p.x + w::Px(w::tok::kSpace1), q.y - 1.5f), ImVec2(q.x - w::Px(w::tok::kSpace1), q.y - 1.5f), Col(theme::Border()), 2.0f);
    dl->AddText(f, px, ImVec2(std::round(p.x + (wdt - tw) * 0.5f), std::floor(p.y + (h - px) * 0.5f)), Col(color), text);
}

// ------------------------------------------------------------------ cards
void DrawControls() {
    PollCapture();
    const KeyCapture& c = Cap();
    w::BeginCard("##controls");
    w::CardHeader("Controls", "Keyboard shortcut for this window");
    const float actionW = std::max(w::ButtonW("Change"), w::ButtonW("Cancel"));
    w::BeginForm("##controls_form", actionW);
    w::FormRow("Menu key", "Shows or hides Paradox. Pick a key the game does not use.");
    const float valueRight = ImGui::GetCursorScreenPos().x + ImGui::CalcItemWidth();
    if (c.active) KeyCap("Press a key", theme::Accent());
    else KeyCap(detail::KeyName(overlay::ToggleKey()).c_str(), theme::Text());
    // A short note beside the key cap, only when it fits in the value column.
    const char* note = c.active ? "Esc cancels" : "Shows or hides Paradox";
    if (ImGui::GetItemRectMax().x + w::Gap() + ImGui::CalcTextSize(note).x <= valueRight) {
        ImGui::SameLine(0.0f, w::Gap());
        ImGui::AlignTextToFramePadding();
        w::Muted(note);
    }
    if (w::FormAction()) {
        if (c.active) {
            if (w::SecondaryButton("Cancel", ImVec2(w::FormActionW(), 0))) Cap().active = false;
        } else if (w::SecondaryButton("Change", ImVec2(w::FormActionW(), 0))) {
            StartCapture();
        }
    }
    w::EndForm();
    w::EndCard();
}

void DrawAppearance() {
    w::BeginCard("##appearance");
    w::CardHeader("Appearance");

    // Interface scale: the slider edits a draft; the new scale is applied once the drag or typing ends.
    static int  s_pct = 100;
    static bool s_dirty = false;
    if (!s_dirty && !ImGui::IsAnyItemActive()) s_pct = static_cast<int>(std::lround(theme::detail::UserScale() * 100.0f));

    w::BeginForm("##appearance_form", w::ButtonW("Reset"));
    w::FormRow("Interface scale", "Applies to every Paradox window. Text is re-rendered at full sharpness after the next launch.");
    if (w::SliderInt("##scale", &s_pct, 75, 200, "%")) {
        s_pct = std::clamp((s_pct + 2) / 5 * 5, 75, 200);
        s_dirty = true;
    }
    if (w::FormAction() && w::SecondaryButton("Reset", ImVec2(w::FormActionW(), 0))) {
        s_pct = 100;
        s_dirty = true;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Back to 100%%");
    if (s_dirty && !ImGui::IsAnyItemActive()) {
        theme::detail::RequestUserScale(static_cast<float>(s_pct) / 100.0f);
        s_dirty = false;
    }

    w::FormRow("Status pill", "A small indicator in the top-right corner of the screen that shows the sync state. While this "
                              "window is open, click it to hide the window or drag it to move it.");
    bool pill = detail::PillEnabled();
    if (w::Toggle("Always visible", &pill)) detail::SetPillEnabled(pill);

    w::FormRow("Window layout", "Moves this window and the status pill back to their default size and position.");
    if (w::SecondaryButton("Reset layout")) {
        detail::ResetLayout();
        Toast(ToastKind::Info, "Window layout reset");
    }
    w::EndForm();
    w::EndCard();
}

void DrawAbout() {
    w::BeginCard("##about");
    char title[64];
    std::snprintf(title, sizeof(title), "%s %s", kProductName, kProductVersion);
    w::CardHeader(title, kProductByline);
    Paragraph("Trainer and multiplayer sync guard for Supreme Ruler 2030. In multiplayer every player runs Paradox, and "
              "each edit is applied on every PC at the same moment and shown in the shared log.");
    w::VSpace(w::GapSm());

    const mem::Module& game = mem::Game();
    char buf[96];
    InfoRow("Project site", kProjectSite);
    InfoRow("Built", FormatCompiled());
    std::snprintf(buf, sizeof(buf), "%s (0x%08X)", FormatBuild(game.timestamp).c_str(), game.timestamp);
    InfoRow("Game build", buf);
    if (game.base) InfoRow("Game module", w::Hex(game.base));
    else InfoRow("Game module", "not found", theme::Warn());
    InfoRow("Signatures file", Utf8(sigs::CurrentFile()));
    InfoRow("Paradox folder", Utf8(paths::Dir()));
    InfoRow("Dear ImGui", IMGUI_VERSION);
    w::VSpace(w::Gap());

    w::BeginButtonRow(2);
    if (w::RowButton("Open project site")) ShellExecuteA(nullptr, "open", kProjectSite, nullptr, nullptr, SW_SHOWNORMAL);
    if (w::RowButton("Open Paradox folder")) {
        const std::wstring& dir = paths::Dir();
        if (!dir.empty()) ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    w::EndButtonRow();
    w::EndCard();
}

void DrawUnload() {
    w::BeginCard("##unload");
    w::BeginCardHeader("Unload", "Remove Paradox from the game");
    w::CardHeaderRight();
    if (w::DangerButton("Unload Paradox",
                        "Paradox will remove its overlay and hooks and unload from the game. Signature edits on the "
                        "Offsets page that were not saved are lost.")) {
        g_unloadRequested.store(true);
        Toast(ToastKind::Info, "Unloading Paradox");
    }
    w::EndCardHeader();
    Paragraph("Removes the overlay and every hook from the game, and frozen values stop being written. In multiplayer, "
              "leave the sync session first so the other players know you are gone. You can load Paradox again later.");
    w::EndCard();
}

void DrawSettings() {
    DrawControls();
    w::CardGap();
    DrawAppearance();
    w::CardGap();
    DrawAbout();
    w::CardGap();
    DrawUnload();
}

} // namespace

void RegisterSettingsPage() {
    RegisterPage(Page{"settings", "Settings", "Tools", "Controls, appearance and about", &DrawSettings, nullptr});
}

} // namespace sc::ui
