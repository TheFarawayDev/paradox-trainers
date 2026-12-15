// Theme: fonts (Segoe UI / Consolas from %WINDIR%\Fonts), palette and the token-based ImGui style.
#include "ui/ui.h"
#include "core/core.h"

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <string>

namespace sc::ui::theme {

// Internal API used by ui.cpp / page_settings.cpp (not part of the public contract).
namespace detail {
void  RequestUserScale(float s);
float UserScale();
void  ApplyPending();
}

namespace {

constexpr ImVec4 Rgb(uint32_t rgb, float a = 1.0f) {
    return ImVec4(((rgb >> 16) & 0xFF) / 255.0f, ((rgb >> 8) & 0xFF) / 255.0f, (rgb & 0xFF) / 255.0f, a);
}

// Palette. Text contrast (WCAG): text on bg 14.9:1, muted on surface 5.4:1, muted on surface2 4.8:1.
constexpr ImVec4 kBg       = Rgb(0x14171B);
constexpr ImVec4 kSurface  = Rgb(0x1B1F24);
constexpr ImVec4 kSurface2 = Rgb(0x232830);
constexpr ImVec4 kBorder   = Rgb(0x2E343D);
constexpr ImVec4 kText     = Rgb(0xE7E9EC);
constexpr ImVec4 kMuted    = Rgb(0x8B94A1);
constexpr ImVec4 kAccent   = Rgb(0x4DB0FF);   // the same azure as the Paradox app
constexpr ImVec4 kGood     = Rgb(0x58B97A);
constexpr ImVec4 kWarn     = Rgb(0xE2B04A);
constexpr ImVec4 kBad      = Rgb(0xE0605A);
constexpr ImVec4 kInfo     = Rgb(0x5B9BD8);

// Font sizes in px at 100% scale (see ui.h).
constexpr float kBodyPx = 15.0f, kSmallPx = 13.0f, kHeadingPx = 18.0f, kTitlePx = 24.0f, kMonoPx = 14.0f;

Fonts      g_fonts;
float      g_dpi = 1.0f;
float      g_user = 1.0f;       // user preference (Settings > UI scale)
float      g_atlasScale = 1.0f; // scale the font atlas was rasterised at
float      g_bodyAtlasPx = 15.0f; // body font size in the atlas (ImFont::FontSize is only set once the atlas is built)
ImGuiStyle g_baseStyle;         // unscaled style, re-scaled on every scale change
std::atomic<float> g_pendingUser{0.0f};

// Glyph ranges. The UI itself is plain ASCII and draws every indicator with ImDrawList (w::DrawIcon);
// Latin-1 covers country names; the dashes and bullet cover text read from the game's data files.
// U+2026 lets ImGui's own text truncation use a real ellipsis. No symbol font is merged: Paradox's
// own strings are ASCII only (docs/UI_KIT.md rule 7).
constexpr ImWchar kTextRanges[] = {0x0020, 0x00FF, 0x2013, 0x2014, 0x2022, 0x2022, 0x2026, 0x2026, 0};

float ClampUser(float s) { return std::clamp(s, 0.75f, 2.0f); }

std::wstring FontsDir() {
    wchar_t buf[MAX_PATH];
    UINT n = GetWindowsDirectoryW(buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return L"C:\\Windows\\Fonts\\";
    return std::wstring(buf, n) + L"\\Fonts\\";
}

bool FileExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

ImFont* LoadFont(ImFontAtlas* atlas, const std::wstring& dir, const wchar_t* file, float px) {
    ImFont* font = nullptr;
    const std::wstring path = dir + file;
    if (FileExists(path)) {
        ImFontConfig fc;
        fc.OversampleH = 2;
        fc.OversampleV = 1;
        std::snprintf(fc.Name, sizeof(fc.Name), "%s %.0fpx", Utf8(file).c_str(), px);
        font = atlas->AddFontFromFileTTF(Utf8(path).c_str(), px, &fc, kTextRanges);
    }
    if (!font) {
        SC_WARN("ui", "font %s not found, using ImGui default", Utf8(file).c_str());
        ImFontConfig fc;
        fc.SizePixels = px;
        return atlas->AddFontDefault(&fc);
    }
    return font;
}

void BuildBaseStyle(ImGuiStyle& s) {
    s = ImGuiStyle();
    s.Alpha = 1.0f;
    s.DisabledAlpha = 0.45f;

    // Sizes are set per scale in ApplyScaledStyle() from the w::tok tokens (see ui.h); only the
    // scale-independent parts live here.
    s.WindowBorderSize = 1;
    s.ChildBorderSize = 1;
    s.PopupBorderSize = 1;
    s.FrameBorderSize = 1;
    s.TabBorderSize = 0;
    s.TabBarBorderSize = 1;
    s.TabBarOverlineSize = 2;
    s.SeparatorTextBorderSize = 1;

    s.WindowTitleAlign = ImVec2(0.0f, 0.5f);
    s.WindowMenuButtonPosition = ImGuiDir_None;
    s.ColorButtonPosition = ImGuiDir_Right;
    s.ButtonTextAlign = ImVec2(0.5f, 0.5f);
    s.SelectableTextAlign = ImVec2(0.0f, 0.5f);
    s.SeparatorTextAlign = ImVec2(0.0f, 0.5f);
    s.SeparatorTextPadding = ImVec2(16, 4);
    s.WindowMinSize = ImVec2(64, 64);
    s.AntiAliasedLines = true;
    s.AntiAliasedFill = true;
    s.HoverDelayShort = 0.15f;
    s.HoverDelayNormal = 0.40f;

    ImVec4* c = s.Colors;
    const ImVec4 none(0, 0, 0, 0);
    c[ImGuiCol_Text] = kText;
    c[ImGuiCol_TextDisabled] = Rgb(0x5E6672);
    c[ImGuiCol_WindowBg] = kBg;
    c[ImGuiCol_ChildBg] = none;
    c[ImGuiCol_PopupBg] = Rgb(0x1E2228, 0.98f);
    c[ImGuiCol_Border] = kBorder;
    c[ImGuiCol_BorderShadow] = none;

    c[ImGuiCol_FrameBg] = kSurface2;
    c[ImGuiCol_FrameBgHovered] = Rgb(0x2A3039);
    c[ImGuiCol_FrameBgActive] = Rgb(0x303742);

    c[ImGuiCol_TitleBg] = kBg;
    c[ImGuiCol_TitleBgActive] = kBg;
    c[ImGuiCol_TitleBgCollapsed] = kBg;
    c[ImGuiCol_MenuBarBg] = kSurface;

    c[ImGuiCol_ScrollbarBg] = none;
    // The same scroll bars as the Paradox app: a quiet blue-grey pill, azure under the pointer.
    c[ImGuiCol_ScrollbarGrab] = Rgb(0x8FB4D6, 0.22f);
    c[ImGuiCol_ScrollbarGrabHovered] = Rgb(0x4DB0FF, 0.55f);
    c[ImGuiCol_ScrollbarGrabActive] = Rgb(0x4DB0FF, 0.90f);

    c[ImGuiCol_CheckMark] = kAccent;
    c[ImGuiCol_SliderGrab] = Rgb(0x8B94A1, 0.75f);   // raw sliders: slim neutral grab, value stays readable
    c[ImGuiCol_SliderGrabActive] = kAccent;

    c[ImGuiCol_Button] = kSurface2;
    c[ImGuiCol_ButtonHovered] = Rgb(0x2C323B);
    c[ImGuiCol_ButtonActive] = Rgb(0x353C47);

    // Neutral selection; the accent is reserved for focus, primary actions and the active nav item.
    c[ImGuiCol_Header] = Rgb(0x2A3039);
    c[ImGuiCol_HeaderHovered] = Rgb(0x262B33);
    c[ImGuiCol_HeaderActive] = Rgb(0x313844);

    c[ImGuiCol_Separator] = kBorder;
    c[ImGuiCol_SeparatorHovered] = Rgb(0x4DB0FF, 0.60f);
    c[ImGuiCol_SeparatorActive] = kAccent;

    c[ImGuiCol_ResizeGrip] = none;
    c[ImGuiCol_ResizeGripHovered] = Rgb(0x4A525F, 0.80f);
    c[ImGuiCol_ResizeGripActive] = Rgb(0x4DB0FF, 0.70f);

    c[ImGuiCol_Tab] = kSurface;
    c[ImGuiCol_TabHovered] = Rgb(0x2A3039);
    c[ImGuiCol_TabSelected] = kSurface2;
    c[ImGuiCol_TabSelectedOverline] = kAccent;
    c[ImGuiCol_TabDimmed] = kSurface;
    c[ImGuiCol_TabDimmedSelected] = kSurface2;
    c[ImGuiCol_TabDimmedSelectedOverline] = none;

    c[ImGuiCol_PlotLines] = kMuted;
    c[ImGuiCol_PlotLinesHovered] = kAccent;
    c[ImGuiCol_PlotHistogram] = kAccent;
    c[ImGuiCol_PlotHistogramHovered] = Rgb(0x7CC4FF);

    c[ImGuiCol_TableHeaderBg] = kSurface2;
    c[ImGuiCol_TableBorderStrong] = kBorder;
    c[ImGuiCol_TableBorderLight] = Rgb(0x262B33);
    c[ImGuiCol_TableRowBg] = none;
    c[ImGuiCol_TableRowBgAlt] = Rgb(0xFFFFFF, 0.018f);

    c[ImGuiCol_TextLink] = kInfo;
    c[ImGuiCol_TextSelectedBg] = Rgb(0x5B9BD8, 0.35f);
    c[ImGuiCol_DragDropTarget] = kAccent;
    c[ImGuiCol_NavCursor] = kAccent;
    c[ImGuiCol_NavWindowingHighlight] = Rgb(0x4DB0FF, 0.70f);
    c[ImGuiCol_NavWindowingDimBg] = Rgb(0x000000, 0.45f);
    c[ImGuiCol_ModalWindowDimBg] = Rgb(0x0A0C0F, 0.62f);
}

// Every size comes from a 4px-grid token, rounded to whole pixels at the current scale. The frame
// padding is derived from the body font so that every single-line control is exactly
// w::tok::kControlH tall (ImGui frame height = font size + 2 * FramePadding.y).
void ApplyScaledStyle() {
    ImGuiStyle& st = ImGui::GetStyle();
    st = g_baseStyle;
    ImGui::GetIO().FontGlobalScale = Scale() / g_atlasScale;
    const float k = Scale();
    auto px = [k](float v) { return std::round(v * k); };
    st.WindowPadding = ImVec2(px(12), px(8));      // tooltips and popups; cards/dialogs push their own
    st.CellPadding = ImVec2(px(8), px(4));
    st.ItemSpacing = ImVec2(px(8), px(8));
    st.ItemInnerSpacing = ImVec2(px(8), px(4));
    st.TouchExtraPadding = ImVec2(0, 0);
    st.IndentSpacing = px(16);
    st.ScrollbarSize = px(10);
    st.GrabMinSize = px(4);                        // raw ImGui sliders: a slim grab that does not hide the value
    st.ColumnsMinSpacing = px(8);
    st.WindowRounding = px(6);
    st.ChildRounding = px(6);
    st.FrameRounding = px(6);
    st.PopupRounding = px(6);
    st.ScrollbarRounding = px(5);
    st.GrabRounding = px(2);
    st.TabRounding = px(6);
    st.SeparatorTextPadding = ImVec2(px(16), px(4));
    st.WindowMinSize = ImVec2(px(32), px(32));
    st.DisplayWindowPadding = ImVec2(px(16), px(16));
    st.DisplaySafeAreaPadding = ImVec2(px(4), px(4));

    const float bodyPx = g_bodyAtlasPx * ImGui::GetIO().FontGlobalScale;
    const float controlH = px(32);
    st.FramePadding = ImVec2(px(12), std::max(1.0f, (controlH - bodyPx) * 0.5f));
}

} // namespace

void Setup(float dpiScale) {
    g_dpi = (dpiScale > 0.25f && dpiScale < 8.0f) ? dpiScale : 1.0f;
    g_user = ClampUser(cfg::GetFloat("ui.scale", 1.0f));
    g_atlasScale = g_dpi * g_user;

    ImGuiIO& io = ImGui::GetIO();
    ImFontAtlas* atlas = io.Fonts;
    atlas->Clear();   // must run before the renderer backend builds the font texture

    const std::wstring dir = FontsDir();
    const float k = g_atlasScale;
    auto px = [k](float v) { return static_cast<float>(static_cast<int>(v * k + 0.5f)); };
    g_bodyAtlasPx = px(kBodyPx);
    g_fonts.body = LoadFont(atlas, dir, L"segoeui.ttf", g_bodyAtlasPx);
    g_fonts.bodyBold = LoadFont(atlas, dir, L"seguisb.ttf", px(kBodyPx));
    g_fonts.small = LoadFont(atlas, dir, L"segoeui.ttf", px(kSmallPx));
    g_fonts.heading = LoadFont(atlas, dir, L"seguisb.ttf", px(kHeadingPx));
    g_fonts.title = LoadFont(atlas, dir, L"seguisb.ttf", px(kTitlePx));
    g_fonts.mono = LoadFont(atlas, dir, L"consola.ttf", px(kMonoPx));
    io.FontDefault = g_fonts.body;

    BuildBaseStyle(g_baseStyle);
    ApplyScaledStyle();
    SC_INFO("ui", "theme ready (dpi %.2f, ui scale %.0f%%)", g_dpi, g_user * 100.0f);
}

const Fonts& F() { return g_fonts; }
float Scale() { return g_dpi * g_user; }

ImVec4 Bg() { return kBg; }
ImVec4 Surface() { return kSurface; }
ImVec4 Surface2() { return kSurface2; }
ImVec4 Border() { return kBorder; }
ImVec4 Text() { return kText; }
ImVec4 TextMuted() { return kMuted; }
ImVec4 Accent() { return kAccent; }
ImVec4 Good() { return kGood; }
ImVec4 Warn() { return kWarn; }
ImVec4 Bad() { return kBad; }
ImVec4 Info() { return kInfo; }

namespace detail {
// UI scale changes apply immediately via FontGlobalScale + re-scaled style; text is re-rasterised
// at the new size on next start (the atlas cannot be rebuilt while the renderer owns it).
void RequestUserScale(float s) { g_pendingUser.store(ClampUser(s)); }
float UserScale() { return g_user; }
void ApplyPending() {
    const float p = g_pendingUser.exchange(0.0f);
    if (p <= 0.0f || p == g_user) return;
    g_user = p;
    ApplyScaledStyle();
    cfg::SetFloat("ui.scale", g_user);
    cfg::Save();
}
} // namespace detail

} // namespace sc::ui::theme
