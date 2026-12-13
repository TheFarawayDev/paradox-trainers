// Theme: fonts (Segoe UI / Consolas from %WINDIR%\Fonts), palette and the token-based ImGui style.
#include "kit/kit.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace paradox::ui::theme {
namespace {

constexpr ImVec4 Rgb(uint32_t rgb, float a = 1.0f)
{
    return ImVec4(((rgb >> 16) & 0xFF) / 255.0f, ((rgb >> 8) & 0xFF) / 255.0f, (rgb & 0xFF) / 255.0f, a);
}

// Palette: navy, baby blue, a light sky tint and gray (the website uses the same tokens). A lighter
// navy than before, so the glass panels and the grid read; surfaces sit close to the background.
// Text contrast (WCAG): text on bg 14.6:1, muted on surface 7.0:1, muted on surface2 5.9:1,
// faint on surface 4.0:1 (hints only), navy on accent 9.8:1.
constexpr ImVec4 kBg = Rgb(0x13233A);
constexpr ImVec4 kSurface = Rgb(0x1B2E4A);
constexpr ImVec4 kSurface2 = Rgb(0x253C5E);
constexpr ImVec4 kInset = Rgb(0x0F1C30);
constexpr ImVec4 kBorder = Rgb(0x36507A);
constexpr ImVec4 kRowLine = Rgb(0x27405F);
constexpr ImVec4 kText = Rgb(0xF1F6FB);
constexpr ImVec4 kMuted = Rgb(0xA9B8CA);
constexpr ImVec4 kDim = Rgb(0x7D8EA6);
constexpr ImVec4 kAccent = Rgb(0x8EC9F2);
constexpr ImVec4 kAccentHover = Rgb(0xA9D8F7);
constexpr ImVec4 kAccentPressed = Rgb(0x6FB6EA);
constexpr ImVec4 kAccentInk = Rgb(0x0E1A2B);
constexpr ImVec4 kSky = Rgb(0xD4ECFB);     // the light tint: highlights, grid glow, headings on art
constexpr ImVec4 kGood = Rgb(0x6CC9A0);
constexpr ImVec4 kWarn = Rgb(0xE8C36A);
constexpr ImVec4 kBad = Rgb(0xE57A7A);
constexpr ImVec4 kInfo = kAccent;

Fonts g_fonts;
float g_scale = 1.0f;

// The UI text is plain ASCII; Latin-1 covers names read from cheat files, U+2026 lets ImGui's own
// truncation use a real ellipsis.
constexpr ImWchar kTextRanges[] = {0x0020, 0x00FF, 0x2026, 0x2026, 0};

std::wstring FontsDir()
{
    wchar_t buf[MAX_PATH];
    const UINT n = GetWindowsDirectoryW(buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return L"C:\\Windows\\Fonts\\";
    return std::wstring(buf, n) + L"\\Fonts\\";
}

std::string Narrow(const std::wstring& w)
{
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

ImFont* LoadFont(ImFontAtlas* atlas, const std::wstring& dir, const wchar_t* file, float px)
{
    const std::wstring path = dir + file;
    const DWORD attr = GetFileAttributesW(path.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        ImFontConfig fc;
        fc.OversampleH = 2;
        fc.OversampleV = 1;
        std::snprintf(fc.Name, sizeof(fc.Name), "%s %.0fpx", Narrow(file).c_str(), static_cast<double>(px));
        if (ImFont* f = atlas->AddFontFromFileTTF(Narrow(path).c_str(), px, &fc, kTextRanges)) return f;
    }
    ImFontConfig fc;
    fc.SizePixels = px;
    return atlas->AddFontDefault(&fc);
}

void ApplyStyle(float k)
{
    ImGuiStyle& s = ImGui::GetStyle();
    s = ImGuiStyle();
    auto px = [k](float v) { return std::round(v * k); };
    s.Alpha = 1.0f;
    s.DisabledAlpha = 0.45f;
    s.WindowBorderSize = 1;
    s.ChildBorderSize = 1;
    s.PopupBorderSize = 1;
    s.FrameBorderSize = 1;
    s.WindowTitleAlign = ImVec2(0.0f, 0.5f);
    s.WindowMenuButtonPosition = ImGuiDir_None;
    s.ButtonTextAlign = ImVec2(0.5f, 0.5f);
    s.SelectableTextAlign = ImVec2(0.0f, 0.5f);
    s.AntiAliasedLines = true;
    s.AntiAliasedFill = true;
    s.HoverDelayShort = 0.15f;
    s.HoverDelayNormal = 0.40f;

    s.WindowPadding = ImVec2(px(12), px(8));
    s.CellPadding = ImVec2(px(8), px(4));
    s.ItemSpacing = ImVec2(px(8), px(8));
    s.ItemInnerSpacing = ImVec2(px(8), px(4));
    s.IndentSpacing = px(16);
    s.ScrollbarSize = px(12);
    s.GrabMinSize = px(4);
    s.WindowRounding = px(10);
    s.ChildRounding = px(10);
    s.FrameRounding = px(6);
    s.PopupRounding = px(10);
    s.ScrollbarRounding = px(4);
    s.GrabRounding = px(2);
    s.WindowMinSize = ImVec2(px(32), px(32));
    s.DisplayWindowPadding = ImVec2(px(16), px(16));
    s.DisplaySafeAreaPadding = ImVec2(px(4), px(4));
    // Frame padding makes every single-line control exactly ControlH (32) tall in the body font.
    const float bodyPx = std::round(15.0f * k);
    s.FramePadding = ImVec2(px(12), std::max(1.0f, (px(32) - bodyPx) * 0.5f));

    ImVec4* c = s.Colors;
    const ImVec4 none(0, 0, 0, 0);
    c[ImGuiCol_Text] = kText;
    c[ImGuiCol_TextDisabled] = kDim;
    c[ImGuiCol_WindowBg] = kBg;
    c[ImGuiCol_ChildBg] = none;
    c[ImGuiCol_PopupBg] = Rgb(0x1D3150, 0.98f);
    c[ImGuiCol_Border] = kBorder;
    c[ImGuiCol_BorderShadow] = none;
    c[ImGuiCol_FrameBg] = kInset;
    c[ImGuiCol_FrameBgHovered] = Rgb(0x12213A);
    c[ImGuiCol_FrameBgActive] = Rgb(0x12213A);
    c[ImGuiCol_TitleBg] = kBg;
    c[ImGuiCol_TitleBgActive] = kBg;
    c[ImGuiCol_TitleBgCollapsed] = kBg;
    c[ImGuiCol_MenuBarBg] = kSurface;
    c[ImGuiCol_ScrollbarBg] = none;
    c[ImGuiCol_ScrollbarGrab] = Rgb(0x2A3D58);
    c[ImGuiCol_ScrollbarGrabHovered] = Rgb(0x3A5172);
    c[ImGuiCol_ScrollbarGrabActive] = Rgb(0x4A6488);
    c[ImGuiCol_CheckMark] = kAccent;
    c[ImGuiCol_SliderGrab] = Rgb(0x95A3B5, 0.75f);
    c[ImGuiCol_SliderGrabActive] = kAccent;
    c[ImGuiCol_Button] = kSurface2;
    c[ImGuiCol_ButtonHovered] = Rgb(0x2C4669);
    c[ImGuiCol_ButtonActive] = Rgb(0x1F3352);
    c[ImGuiCol_Header] = Rgb(0x223654);
    c[ImGuiCol_HeaderHovered] = Rgb(0x1C2E48);
    c[ImGuiCol_HeaderActive] = Rgb(0x27405F);
    c[ImGuiCol_Separator] = kBorder;
    c[ImGuiCol_SeparatorHovered] = Rgb(0x8EC9F2, 0.60f);
    c[ImGuiCol_SeparatorActive] = kAccent;
    c[ImGuiCol_ResizeGrip] = none;
    c[ImGuiCol_ResizeGripHovered] = none;
    c[ImGuiCol_ResizeGripActive] = none;
    c[ImGuiCol_TableHeaderBg] = kSurface2;
    c[ImGuiCol_TableBorderStrong] = kBorder;
    c[ImGuiCol_TableBorderLight] = kRowLine;
    c[ImGuiCol_TableRowBg] = none;
    c[ImGuiCol_TableRowBgAlt] = Rgb(0xFFFFFF, 0.018f);
    c[ImGuiCol_TextLink] = kInfo;
    c[ImGuiCol_TextSelectedBg] = Rgb(0x8EC9F2, 0.30f);
    c[ImGuiCol_NavCursor] = kAccent;
    c[ImGuiCol_NavWindowingHighlight] = Rgb(0x8EC9F2, 0.70f);
    c[ImGuiCol_NavWindowingDimBg] = Rgb(0x000000, 0.45f);
    c[ImGuiCol_ModalWindowDimBg] = Rgb(0x050B14, 0.62f);
}

}  // namespace

void Setup(float scale)
{
    g_scale = (scale > 0.25f && scale < 8.0f) ? scale : 1.0f;
    ImGuiIO& io = ImGui::GetIO();
    ImFontAtlas* atlas = io.Fonts;
    atlas->Clear();
    const std::wstring dir = FontsDir();
    const float k = g_scale;
    auto px = [k](float v) { return std::round(v * k); };
    g_fonts.body = LoadFont(atlas, dir, L"segoeui.ttf", px(15));
    g_fonts.bodyBold = LoadFont(atlas, dir, L"seguisb.ttf", px(15));
    g_fonts.smallText = LoadFont(atlas, dir, L"segoeui.ttf", px(13));
    g_fonts.brand = LoadFont(atlas, dir, L"seguisb.ttf", px(16));
    g_fonts.heading = LoadFont(atlas, dir, L"seguisb.ttf", px(18));
    g_fonts.title = LoadFont(atlas, dir, L"seguisb.ttf", px(24));
    g_fonts.mono = LoadFont(atlas, dir, L"consola.ttf", px(14));
    g_fonts.monoSmall = LoadFont(atlas, dir, L"consola.ttf", px(12));
    g_fonts.display = LoadFont(atlas, dir, L"seguisb.ttf", px(40));
    g_fonts.hero = LoadFont(atlas, dir, L"seguisb.ttf", px(32));
    io.FontDefault = g_fonts.body;
    io.FontGlobalScale = 1.0f;
    ApplyStyle(k);
}

const Fonts& F() { return g_fonts; }
float Scale() { return g_scale; }

ImVec4 Bg() { return kBg; }
ImVec4 Surface() { return kSurface; }
ImVec4 Surface2() { return kSurface2; }
ImVec4 Border() { return kBorder; }
ImVec4 RowLine() { return kRowLine; }
ImVec4 Text() { return kText; }
ImVec4 TextMuted() { return kMuted; }
ImVec4 TextDim() { return kDim; }
ImVec4 Accent() { return kAccent; }
ImVec4 Sky() { return kSky; }
ImVec4 AccentHover() { return kAccentHover; }
ImVec4 AccentPressed() { return kAccentPressed; }
ImVec4 AccentInk() { return kAccentInk; }
ImVec4 Inset() { return kInset; }
ImVec4 Good() { return kGood; }
ImVec4 Warn() { return kWarn; }
ImVec4 Bad() { return kBad; }
ImVec4 Info() { return kInfo; }

}  // namespace paradox::ui::theme
