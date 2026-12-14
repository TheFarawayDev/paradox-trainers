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

// Palette (the website uses the same tokens): matte slate-grey surfaces, flat cards with hairline
// edges and no shadows, and one blue accent. Blue shows only in the accent, in small bars and dots, and in the two
// soft lights behind the window; the surfaces themselves stay grey.
// Two accent tones: kAccent is the light blue for text, icons and dots on dark; kAccentFill is the
// deeper blue for filled controls (primary button, active menu item, switches), with white on it.
// Text contrast (WCAG): text on surface 8.9:1, muted on surface 5.9:1, faint on surface 3.9:1
// (hints only), accent on surface 5.0:1, white on the accent fill 4.6:1.
constexpr ImVec4 kBg = Rgb(0x363944);
constexpr ImVec4 kBgLift = Rgb(0x3A3D49);   // top of the window
constexpr ImVec4 kBgDeep = Rgb(0x31343E);   // bottom of the window
constexpr ImVec4 kSurface = Rgb(0x444755);
constexpr ImVec4 kSurface2 = Rgb(0x525567);
constexpr ImVec4 kInset = Rgb(0x30333D);
constexpr ImVec4 kBorder = Rgb(0x636679);
constexpr ImVec4 kRowLine = Rgb(0x525564);
constexpr ImVec4 kText = Rgb(0xF8F8FB);
constexpr ImVec4 kMuted = Rgb(0xCDCFDA);
constexpr ImVec4 kDim = Rgb(0xA6A9B9);
constexpr ImVec4 kAccent = Rgb(0x9AC2FF);
constexpr ImVec4 kAccentFill = Rgb(0x2F6FEB);
constexpr ImVec4 kAccent2 = Rgb(0x3878EE);  // the far end of the (slight) gradient on filled controls
constexpr ImVec4 kAccentHover = Rgb(0x4580F2);    // the fill, hovered
constexpr ImVec4 kAccentPressed = Rgb(0x245BCC);  // the fill, pressed
constexpr ImVec4 kAccentInk = Rgb(0xFFFFFF);      // text and icons on the fill
constexpr ImVec4 kSky = Rgb(0xE6EEFF);     // the light tint: highlights, grid glow, headings on art
constexpr ImVec4 kViolet = Rgb(0x8EA6FF);  // periwinkle, a second tone for art
constexpr ImVec4 kAqua = Rgb(0x7FB6FF);    // light sky blue, the second background light
constexpr ImVec4 kGood = Rgb(0x4ADE94);
constexpr ImVec4 kWarn = Rgb(0xFFC857);
constexpr ImVec4 kBad = Rgb(0xFF6B81);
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
    s.WindowRounding = px(16);
    s.ChildRounding = px(16);
    s.FrameRounding = px(16);   // single-line controls (32 tall) are pills
    s.PopupRounding = px(16);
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
    c[ImGuiCol_PopupBg] = Rgb(0x444755, 0.99f);
    c[ImGuiCol_Border] = kBorder;
    c[ImGuiCol_BorderShadow] = none;
    c[ImGuiCol_FrameBg] = Rgb(0x30333D, 0.90f);
    c[ImGuiCol_FrameBgHovered] = Rgb(0x353843, 0.95f);
    c[ImGuiCol_FrameBgActive] = Rgb(0x353843, 1.0f);
    c[ImGuiCol_TitleBg] = kBg;
    c[ImGuiCol_TitleBgActive] = kBg;
    c[ImGuiCol_TitleBgCollapsed] = kBg;
    c[ImGuiCol_MenuBarBg] = kSurface;
    c[ImGuiCol_ScrollbarBg] = none;
    c[ImGuiCol_ScrollbarGrab] = Rgb(0xFFFFFF, 0.14f);
    c[ImGuiCol_ScrollbarGrabHovered] = Rgb(0xFFFFFF, 0.24f);
    c[ImGuiCol_ScrollbarGrabActive] = Rgb(0xFFFFFF, 0.34f);
    c[ImGuiCol_CheckMark] = kAccent;
    c[ImGuiCol_SliderGrab] = Rgb(0xCDCFDA, 0.75f);
    c[ImGuiCol_SliderGrabActive] = kAccent;
    c[ImGuiCol_Button] = kSurface2;
    c[ImGuiCol_ButtonHovered] = Rgb(0x5D6074);
    c[ImGuiCol_ButtonActive] = Rgb(0x4A4D5D);
    c[ImGuiCol_Header] = Rgb(0x525567);
    c[ImGuiCol_HeaderHovered] = Rgb(0x4B4E5F);
    c[ImGuiCol_HeaderActive] = Rgb(0x5A5D72);
    c[ImGuiCol_Separator] = kBorder;
    c[ImGuiCol_SeparatorHovered] = Rgb(0x9AC2FF, 0.60f);
    c[ImGuiCol_SeparatorActive] = kAccent;
    c[ImGuiCol_ResizeGrip] = none;
    c[ImGuiCol_ResizeGripHovered] = none;
    c[ImGuiCol_ResizeGripActive] = none;
    c[ImGuiCol_TableHeaderBg] = kSurface2;
    c[ImGuiCol_TableBorderStrong] = kBorder;
    c[ImGuiCol_TableBorderLight] = kRowLine;
    c[ImGuiCol_TableRowBg] = none;
    c[ImGuiCol_TableRowBgAlt] = Rgb(0xFFFFFF, 0.025f);
    c[ImGuiCol_TextLink] = kInfo;
    c[ImGuiCol_TextSelectedBg] = Rgb(0x2F6FEB, 0.50f);
    c[ImGuiCol_NavCursor] = kAccent;
    c[ImGuiCol_NavWindowingHighlight] = Rgb(0x9AC2FF, 0.70f);
    c[ImGuiCol_NavWindowingDimBg] = Rgb(0x000000, 0.45f);
    c[ImGuiCol_ModalWindowDimBg] = Rgb(0x16171D, 0.55f);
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
ImVec4 BgLift() { return kBgLift; }
ImVec4 BgDeep() { return kBgDeep; }
ImVec4 Accent2() { return kAccent2; }
ImVec4 AccentFill() { return kAccentFill; }
ImVec4 Violet() { return kViolet; }
ImVec4 Aqua() { return kAqua; }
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
