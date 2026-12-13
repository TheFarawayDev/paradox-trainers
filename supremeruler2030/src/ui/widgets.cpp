// Widget kit: the layout system (tokens, card/form/column/table helpers) and the small, consistent
// building blocks used by every page. See the LAYOUT SYSTEM block in ui.h and docs/UI_KIT.md.
#include "ui/ui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace sc::ui::w {
namespace {

float S(float v) { return v * theme::Scale(); }

ImVec4 Alpha(ImVec4 c, float a) { c.w *= a; return c; }
ImVec4 Mix(ImVec4 a, ImVec4 b, float t) {
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}
ImU32 Col(ImVec4 c) { return ImGui::GetColorU32(c); }   // applies style alpha (disabled state)
const ImVec4 kWhite(1, 1, 1, 1);
const ImVec4 kNone(0, 0, 0, 0);

// Effective pixel size of a font inside the current window.
float FontPx(ImFont* f) {
    if (!f) return ImGui::GetFontSize();
    return f->FontSize * ImGui::GetIO().FontGlobalScale;
}
ImFont* FontOr(ImFont* f) { return f ? f : ImGui::GetFont(); }
float TextW(ImFont* f, const char* text, const char* end = nullptr) {
    f = FontOr(f);
    return f->CalcTextSizeA(FontPx(f), FLT_MAX, 0.0f, text, end).x;
}
float Ascent(ImFont* f) { f = FontOr(f); return f->Ascent * FontPx(f) / f->FontSize; }

// Baseline offset of the current line (non-zero after AlignTextToFramePadding / next to frames).
float LineBaseOffset() { return ImGui::GetCurrentWindow()->DC.CurrLineTextBaseOffset; }

void TextColoredU(ImVec4 c, const char* text, const char* end = nullptr) {
    ImGui::PushStyleColor(ImGuiCol_Text, c);
    ImGui::TextUnformatted(text, end);
    ImGui::PopStyleColor();
}

// Frame padding that makes a frame in the *current* font exactly ControlH() tall.
void PushControlPadding() {
    const float fy = std::max(0.0f, (ControlH() - ImGui::GetFontSize()) * 0.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, fy));
}

// The ellipsis ImGui itself uses for this font (U+2026 when the font has it), as UTF-8.
std::string EllipsisFor(ImFont* f) {
    f = FontOr(f);
    if (f->EllipsisCharCount == 1 && f->EllipsisChar) {
        char buf[5] = {};
        ImTextCharToUtf8(buf, f->EllipsisChar);
        return buf;
    }
    return "...";
}

bool IsCont(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }

// Cuts text at the end to fit maxW ("Aden Protect..."), never splitting a UTF-8 sequence.
std::string EndEllipsis(ImFont* f, const char* text, const char* end, float maxW, bool* clipped) {
    f = FontOr(f);
    if (!end) end = text + std::strlen(text);
    *clipped = false;
    if (TextW(f, text, end) <= maxW) return std::string(text, end);
    *clipped = true;
    const std::string ell = EllipsisFor(f);
    const float budget = maxW - TextW(f, ell.c_str());
    const char* p = end;
    while (p > text && TextW(f, text, p) > budget) {
        do --p; while (p > text && IsCont(*p));
    }
    while (p > text && p[-1] == ' ') --p;
    return std::string(text, p) + ell;
}

// Shortens text to fit maxW as "head...tail" (tail gets the extra: file names matter most).
std::string MiddleEllipsis(ImFont* f, const char* text, float maxW) {
    f = FontOr(f);
    const size_t len = std::strlen(text);
    if (maxW <= 0.0f || TextW(f, text, text + len) <= maxW) return std::string(text, len);
    const std::string ell = EllipsisFor(f);
    const float budget = maxW - TextW(f, ell.c_str());
    size_t head = 0, tail = 0;
    bool growTail = true;
    for (int guard = 0; guard < 4096 && head + tail < len; ++guard, growTail = !growTail) {
        size_t nh = head, nt = tail;
        if (growTail) {
            do ++nt; while (nt < len - head && IsCont(text[len - nt]));
        } else {
            do ++nh; while (nh < len - tail && IsCont(text[nh]));
        }
        const float wNew = TextW(f, text, text + nh) + TextW(f, text + len - nt, text + len);
        if (wNew > budget) break;
        head = nh;
        tail = nt;
    }
    std::string out(text, head);
    out += ell;
    out.append(text + len - tail, tail);
    return out;
}

// Draws text horizontally centred within [x0, x0 + width], word-wrapped at maxWidth.
void CenteredWrapped(const char* text, ImFont* font, ImVec4 color, float x0, float width, float maxWidth) {
    font = FontOr(font);
    ImGui::PushFont(font);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, Px(4)));
    const float px = ImGui::GetFontSize();
    const float scale = px / font->FontSize;
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    const char* p = text;
    const char* end = text + std::strlen(text);
    while (p <= end) {
        const char* nl = static_cast<const char*>(std::memchr(p, '\n', static_cast<size_t>(end - p)));
        const char* paraEnd = nl ? nl : end;
        const char* s = p;
        if (s == paraEnd) ImGui::NewLine();
        while (s < paraEnd) {
            const char* lineEnd = font->CalcWordWrapPositionA(scale, s, paraEnd, maxWidth);
            if (lineEnd <= s) lineEnd = s + 1;
            const char* trimmed = lineEnd;
            while (trimmed > s && (trimmed[-1] == ' ' || trimmed[-1] == '\t')) --trimmed;
            const float lw = font->CalcTextSizeA(px, FLT_MAX, 0.0f, s, trimmed).x;
            ImGui::SetCursorPosX(x0 + std::max(0.0f, (width - lw) * 0.5f));
            ImGui::TextUnformatted(s, trimmed);
            s = lineEnd;
            while (s < paraEnd && (*s == ' ' || *s == '\t')) ++s;
        }
        if (!nl) break;
        p = nl + 1;
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    ImGui::PopFont();
}

// ---- number parsing ("1.5B", "200M", "12,000", "$3.2k", "-50m", "75%")
bool ParseNumber(const char* text, double& out) {
    std::string s;
    for (const char* p = text; *p; ++p) {
        const char c = *p;
        if (c == ',' || c == '_' || c == '$' || c == ' ' || c == '\t' || c == '%') continue;
        s.push_back(c);
    }
    if (s.empty()) return false;
    double mul = 1.0;
    const char last = static_cast<char>(std::toupper(static_cast<unsigned char>(s.back())));
    switch (last) {
    case 'K': mul = 1e3; break;
    case 'M': mul = 1e6; break;
    case 'B': mul = 1e9; break;
    case 'T': mul = 1e12; break;
    default: break;
    }
    if (mul != 1.0) s.pop_back();
    if (s.empty()) return false;
    char* endp = nullptr;
    const double v = std::strtod(s.c_str(), &endp);
    if (!endp || *endp != '\0' || !std::isfinite(v)) return false;
    out = v * mul;
    return std::isfinite(out);
}

std::string EditableNumber(double v) {
    if (v == std::floor(v) && std::fabs(v) < 1e15) return Number(v, 0);
    return Number(v, 2);
}

// ---- state for the layout helpers
int g_cardDepth = 0;

struct HeaderState { bool right = false; };
std::vector<HeaderState> g_headers;

struct RightGroup { ImGuiID key; };
std::vector<RightGroup> g_rightGroups;

struct ColumnsState { int n = 1; int col = -1; int row = -1; float gutter = 0.0f; };
std::vector<ColumnsState> g_columns;

struct FormState { float x0 = 0.0f, width = 0.0f, labelW = 0.0f, actionW = 0.0f; };
std::vector<FormState> g_forms;

struct ButtonRowState { int count = 0, index = 0; bool equal = false, right = false; float w = 0.0f; };
std::vector<ButtonRowState> g_buttonRows;

struct TableState {
    ImGuiID id = 0;
    int     cols = 0, setup = 0;
    bool    dense = false;
    float   rowH = 0.0f, lineH = 0.0f;
    Align   align[64] = {};
};
std::vector<TableState> g_tables;

TableState* CurrentKitTable() {
    ImGuiTable* t = ImGui::GetCurrentTable();
    if (!t || g_tables.empty() || g_tables.back().id != t->ID) return nullptr;
    return &g_tables.back();
}

Align ColumnAlign() {
    const TableState* st = CurrentKitTable();
    const int c = ImGui::TableGetColumnIndex();
    if (!st || c < 0 || c >= 64) return Align::Left;
    return st->align[c];
}

// Title + optional hint, baseline-aligned, as one item of the given height (vertically centred).
void TitleItem(const char* title, const char* hint, float height) {
    const theme::Fonts& f = theme::F();
    ImFont* tf = FontOr(f.bodyBold);
    ImFont* hf = FontOr(f.small);
    const float tpx = FontPx(tf), hpx = FontPx(hf);
    const char* tEnd = ImGui::FindRenderedTextEnd(title);
    const float tw = TextW(tf, title, tEnd);
    const bool hasHint = hint && *hint;
    const float hw = hasHint ? TextW(hf, hint) : 0.0f;
    const float total = tw + (hasHint ? GapSm() + hw : 0.0f);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(total, height));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float ty = std::floor(p.y + (height - tpx) * 0.5f);
    dl->AddText(tf, tpx, ImVec2(p.x, ty), Col(theme::Text()), title, tEnd);
    if (hasHint) {
        const float baseline = ty + Ascent(tf);
        dl->AddText(hf, hpx, ImVec2(p.x + tw + GapSm(), std::round(baseline - Ascent(hf))), Col(theme::TextMuted()), hint);
    }
}

// Natural width of a kit button label (body font; bold labels fit inside the same padding).
float LabelButtonW(const char* label) {
    const char* end = ImGui::FindRenderedTextEnd(label);
    return std::round(TextW(theme::F().body, label, end) + ImGui::GetStyle().FramePadding.x * 2.0f);
}

void PushButtonColors(ButtonKind kind, int& colors, int& vars) {
    colors = 0;
    vars = 0;
    switch (kind) {
    case ButtonKind::Primary: {
        const ImVec4 a = theme::Accent();
        ImGui::PushStyleColor(ImGuiCol_Button, a);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Mix(a, kWhite, 0.10f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, Mix(a, ImVec4(0, 0, 0, 1), 0.12f));
        ImGui::PushStyleColor(ImGuiCol_Text, theme::Bg());
        ImGui::PushStyleColor(ImGuiCol_Border, a);
        colors = 5;
        break;
    }
    case ButtonKind::Danger: {
        const ImVec4 bad = theme::Bad();
        ImGui::PushStyleColor(ImGuiCol_Button, Alpha(bad, 0.12f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Alpha(bad, 0.22f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, Alpha(bad, 0.32f));
        ImGui::PushStyleColor(ImGuiCol_Text, Mix(bad, kWhite, 0.18f));
        ImGui::PushStyleColor(ImGuiCol_Border, Alpha(bad, 0.45f));
        colors = 5;
        break;
    }
    case ButtonKind::Ghost:
        ImGui::PushStyleColor(ImGuiCol_Button, kNone);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme::Surface2());
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, Mix(theme::Surface2(), kWhite, 0.05f));
        ImGui::PushStyleColor(ImGuiCol_Border, kNone);
        colors = 4;
        break;
    case ButtonKind::Secondary:
        break;
    }
}

// Dialog-styled confirm button (filled red) used by DangerButton's dialog.
bool FilledDanger(const char* label, ImVec2 size) {
    const ImVec4 bad = theme::Bad();
    ImGui::PushStyleColor(ImGuiCol_Button, bad);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Mix(bad, kWhite, 0.10f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, Mix(bad, ImVec4(0, 0, 0, 1), 0.12f));
    ImGui::PushStyleColor(ImGuiCol_Text, theme::Bg());
    ImGui::PushStyleColor(ImGuiCol_Border, bad);
    ImGui::PushFont(theme::F().bodyBold);
    const bool r = ImGui::Button(label, size);
    ImGui::PopFont();
    ImGui::PopStyleColor(5);
    return r;
}

// ---- numeric field core (InputNumber / InputMoney / Slider value / table cells)
struct NumEdit {
    ImGuiID id = 0;
    char    buf[64] = {};
    char    orig[64] = {};
};
NumEdit g_num;

enum class NumStyle : uint8_t { Plain, Signed, Money };

std::string FormatNum(double v, int decimals, NumStyle style, const char* suffix) {
    std::string s;
    switch (style) {
    case NumStyle::Signed: s = Signed(v, decimals); break;
    case NumStyle::Money: s = EditableNumber(v); break;
    case NumStyle::Plain: s = Number(v, decimals); break;
    }
    if (suffix) s += suffix;
    return s;
}

bool NumberField(const char* label, double* v, int decimals, double min, double max, NumStyle style, const char* suffix) {
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    if (win->SkipItems) return false;
    const float width = ImGui::CalcItemWidth();
    const ImGuiID id = ImGui::GetID(label);
    const bool editing = g_num.id == id;
    char display[64];
    std::snprintf(display, sizeof(display), "%s", FormatNum(*v, decimals, style, suffix).c_str());
    char* target = editing ? g_num.buf : display;

    ImGui::PushFont(theme::F().mono);
    PushControlPadding();
    const bool activeNow = ImGui::GetActiveID() == id;
    if (!activeNow) ImGui::PushStyleColor(ImGuiCol_Text, kNone);   // drawn right-aligned below instead
    ImGui::SetNextItemWidth(width);
    ImGui::InputText(label, target, sizeof(display), ImGuiInputTextFlags_AutoSelectAll | ImGuiInputTextFlags_CharsNoBlank);
    if (!activeNow) ImGui::PopStyleColor();
    const ImVec2 mn = ImGui::GetItemRectMin();
    const ImVec2 mx(mn.x + width, mn.y + ImGui::GetFrameHeight());
    if (!activeNow) {
        ImFont* f = ImGui::GetFont();
        const float px = ImGui::GetFontSize();
        const float padX = ImGui::GetStyle().FramePadding.x;
        const char* shown = editing ? g_num.buf : display;
        const float tw = f->CalcTextSizeA(px, FLT_MAX, 0.0f, shown).x;
        const float x = std::max(mn.x + padX, mx.x - padX - tw);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->PushClipRect(ImVec2(mn.x + 1, mn.y), ImVec2(mx.x - 1, mx.y), true);
        dl->AddText(f, px, ImVec2(x, std::floor(mn.y + (mx.y - mn.y - px) * 0.5f)), Col(theme::Text()), shown);
        dl->PopClipRect();
    }
    ImGui::PopStyleVar();
    ImGui::PopFont();

    bool changed = false;
    if (ImGui::IsItemActivated()) {
        g_num.id = id;
        std::memcpy(g_num.buf, target, sizeof(g_num.buf));
        g_num.buf[sizeof(g_num.buf) - 1] = '\0';
        std::memcpy(g_num.orig, display, sizeof(g_num.orig));
        g_num.orig[sizeof(g_num.orig) - 1] = '\0';
    }
    if (g_num.id == id) {
        double parsed = 0.0;
        const bool ok = ParseNumber(g_num.buf, parsed);
        if (ImGui::IsItemActive()) {
            if (!ok && g_num.buf[0]) ImGui::GetWindowDrawList()->AddRect(mn, mx, Col(theme::Bad()), ImGui::GetStyle().FrameRounding);
            if (style == NumStyle::Money && ImGui::BeginTooltip()) {
                if (ok) {
                    TextColoredU(theme::TextMuted(), "=");
                    ImGui::SameLine();
                    ImGui::TextUnformatted(Money(parsed).c_str());
                } else {
                    TextColoredU(theme::Bad(), "Not a number");
                }
                ImGui::PushFont(theme::F().small);
                TextColoredU(theme::TextMuted(), "Accepts 1.5B, 200M, 12K or 12,000. Enter applies, Esc cancels.");
                ImGui::PopFont();
                ImGui::EndTooltip();
            }
        } else {
            const bool textChanged = std::strcmp(g_num.buf, g_num.orig) != 0;
            if (ImGui::IsItemDeactivatedAfterEdit() && textChanged && ok) {
                parsed = std::clamp(parsed, min, max);
                if (decimals >= 0 && style != NumStyle::Money) {
                    const double p = std::pow(10.0, decimals);
                    parsed = std::round(parsed * p) / p;
                }
                if (parsed != *v) {
                    *v = parsed;
                    changed = true;
                }
            }
            g_num.id = 0;
        }
    } else if (style == NumStyle::Money && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
        ImGui::SetTooltip("%s", Money(*v).c_str());
    }
    return changed;
}

void DrawBrandMarkAt(ImDrawList* dl, ImVec2 p, float size) {
    const float r = std::round(size * 0.26f);
    dl->AddRectFilled(p, ImVec2(p.x + size, p.y + size), Col(theme::Accent()), r);
    const ImVec2 c(p.x + size * 0.5f, p.y + size * 0.5f);
    const float rr = size * 0.21f, d = size * 0.11f, th = std::max(1.5f, size * 0.09f);
    const ImU32 ink = Col(theme::Bg());
    dl->AddCircle(ImVec2(c.x - d, c.y), rr, ink, 24, th);
    dl->AddCircle(ImVec2(c.x + d, c.y), rr, ink, 24, th);
}

} // namespace

// ------------------------------------------------------------------ tokens

float Px(float logical) { return std::round(logical * theme::Scale()); }
float ControlH() { return Px(tok::kControlH); }
float Pad() { return Px(tok::kCardPad); }
float Gap() { return Px(tok::kCardGap); }
float GapSm() { return Px(tok::kRowGap); }
float Radius() { return Px(tok::kRadius); }
float RadiusSm() { return Px(tok::kRadiusSm); }
float LabelW() { return Px(tok::kLabelW); }
float Stroke() { return std::max(1.0f, S(tok::kStroke)); }

// ------------------------------------------------------------------ layout

void VSpace(float px) {
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    if (win->SkipItems) return;
    const float prevBottom = win->DC.CursorPosPrevLine.y + win->DC.PrevLineSize.y;
    // Moves the cursor directly (not SetCursorPos) so a trailing VSpace never asserts or grows a window.
    win->DC.CursorPos.y = std::floor(prevBottom + px);
}

void CardGap() { VSpace(Gap()); }

void SameRow() { ImGui::SameLine(0.0f, GapSm()); }

void AlignRight(float width) {
    const float avail = ImGui::GetContentRegionAvail().x;
    if (avail > width) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - width);
}

void BeginRightGroup(const char* id) {
    const ImGuiID key = ImGui::GetID(id);
    const float wPrev = ImGui::GetStateStorage()->GetFloat(key, 0.0f);
    if (wPrev > 0.0f) AlignRight(wPrev);
    ImGui::PushID(id);
    ImGui::BeginGroup();
    g_rightGroups.push_back({key});
}

void EndRightGroup() {
    ImGui::EndGroup();
    ImGui::PopID();
    if (g_rightGroups.empty()) return;
    const ImGuiID key = g_rightGroups.back().key;
    g_rightGroups.pop_back();
    ImGui::GetStateStorage()->SetFloat(key, ImGui::GetItemRectSize().x);
}

float EqualW(int n, float gutter) {
    n = std::max(1, n);
    if (gutter < 0.0f) gutter = GapSm();
    const float avail = ImGui::GetContentRegionAvail().x;
    return std::max(1.0f, std::floor((avail - gutter * static_cast<float>(n - 1)) / static_cast<float>(n)));
}

float ButtonW(const char* label) { return std::max(ControlH(), LabelButtonW(label)); }

float ToggleW(const char* label) {
    const char* end = ImGui::FindRenderedTextEnd(label);
    const float tw = TextW(theme::F().body, label, end);
    return std::round(S(32)) + (tw > 0.0f ? ImGui::GetStyle().ItemInnerSpacing.x + tw : 0.0f);
}

float HelpW() { return Px(16); }

void Divider() {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float wdt = ImGui::GetContentRegionAvail().x;
    ImGui::Dummy(ImVec2(wdt, 1.0f));
    ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x, p.y + 0.5f), ImVec2(p.x + wdt, p.y + 0.5f), Col(theme::Border()));
}

bool BeginColumns(const char* id, int columns, float gutter) {
    columns = std::clamp(columns, 1, 64);
    if (gutter < 0.0f) gutter = Gap();
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(gutter * 0.5f, 0.0f));
    const bool ok = ImGui::BeginTable(id, columns,
                                      ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoPadOuterX | ImGuiTableFlags_NoSavedSettings);
    ImGui::PopStyleVar();
    if (ok) {
        for (int i = 0; i < columns; ++i) ImGui::TableSetupColumn(nullptr, ImGuiTableColumnFlags_WidthStretch, 1.0f);
        g_columns.push_back({columns, -1, -1, gutter});
    }
    return ok;
}

void NextColumn() {
    if (g_columns.empty()) return;
    ColumnsState& c = g_columns.back();
    if (c.col < 0 || c.col >= c.n - 1) {
        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(c.gutter * 0.5f, 0.0f));
        ImGui::TableNextRow();
        ImGui::PopStyleVar();
        ++c.row;
        c.col = 0;
    } else {
        ++c.col;
    }
    ImGui::TableSetColumnIndex(c.col);
    if (c.row > 0) ImGui::GetCurrentWindow()->DC.CursorPos.y += c.gutter;   // vertical gutter = horizontal
}

void EndColumns() {
    ImGui::EndTable();
    if (!g_columns.empty()) g_columns.pop_back();
}

// ------------------------------------------------------------------ text / structure

void PageHeader(const char* title, const char* subtitle) {
    const theme::Fonts& f = theme::F();
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, Px(4)));
    ImGui::PushFont(f.title);
    ImGui::TextUnformatted(title);
    ImGui::PopFont();
    if (subtitle && *subtitle) TextColoredU(theme::TextMuted(), subtitle);
    ImGui::PopStyleVar();
    VSpace(Px(tok::kSpace6));
}

void CardHeader(const char* title, const char* hint) {
    BeginCardHeader(title, hint);
    EndCardHeader();
}

void BeginCardHeader(const char* title, const char* hint) {
    ImGui::AlignTextToFramePadding();   // later items on this row centre on ControlH
    TitleItem(title, hint, ControlH());
    ImGui::SameLine(0.0f, GapSm());
    g_headers.push_back({});
}

void CardHeaderRight() {
    if (!ImGui::GetCurrentWindow()->DC.IsSameLine) ImGui::SameLine(0.0f, GapSm());
    BeginRightGroup("##card_header_right");
    if (!g_headers.empty()) g_headers.back().right = true;
}

void EndCardHeader() {
    const bool right = !g_headers.empty() && g_headers.back().right;
    if (!g_headers.empty()) g_headers.pop_back();
    if (right) EndRightGroup();
    else if (ImGui::GetCurrentWindow()->DC.IsSameLine) ImGui::NewLine();
    VSpace(Px(tok::kSpace3));
}

void SectionTitle(const char* text, const char* hint) {
    if (g_cardDepth > 0) {
        CardHeader(text, hint);
        return;
    }
    // Section label above a card: text-height row, GapSm() to the card.
    const float h = FontPx(theme::F().bodyBold);
    TitleItem(text, hint, h);
    VSpace(GapSm());
}

bool BeginCard(const char* id, ImVec2 size) {
    ImGuiChildFlags flags = ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding;
    if (size.y == 0.0f) flags |= ImGuiChildFlags_AutoResizeY;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::Surface());
    ImGui::PushStyleColor(ImGuiCol_Border, theme::Border());
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Pad(), Pad()));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, Radius());
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
    const bool open = ImGui::BeginChild(id, size, flags, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);
    ++g_cardDepth;
    return open;
}

void EndCard() {
    if (g_cardDepth > 0) --g_cardDepth;
    ImGui::EndChild();
}

void Caption(const char* text) {
    ImGui::PushFont(theme::F().small);
    ImGui::PushStyleColor(ImGuiCol_Text, theme::TextMuted());
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

void Muted(const char* text) { TextColoredU(theme::TextMuted(), text); }

void Stat(const char* label, const char* value, const char* sub, ImVec4 subColor) {
    const theme::Fonts& f = theme::F();
    ImGui::BeginGroup();
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, Px(4)));
    ImGui::PushFont(f.small);
    TextColoredU(theme::TextMuted(), label);
    ImGui::PopFont();
    ImGui::PushFont(f.heading);
    ImGui::TextUnformatted(value);
    ImGui::PopFont();
    // The sub line is always reserved so stat tiles placed side by side have identical heights.
    ImGui::PushFont(f.small);
    TextColoredU(subColor.w > 0.0f ? subColor : theme::TextMuted(), (sub && *sub) ? sub : " ");
    ImGui::PopFont();
    ImGui::PopStyleVar();
    ImGui::EndGroup();
}

void StatusDot(ImVec4 color, float radius) {
    const float r = S(radius);
    const float lineH = ImGui::GetTextLineHeight();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float cy = p.y + LineBaseOffset() + lineH * 0.5f;
    ImGui::Dummy(ImVec2(r * 2.0f, lineH));
    ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(p.x + r, cy), r, Col(color));
}

void Badge(const char* text, ImVec4 color) {
    const char* end = ImGui::FindRenderedTextEnd(text);
    const float lineH = ImGui::GetTextLineHeight();
    const float baseOff = LineBaseOffset();
    ImFont* f = FontOr(theme::F().small);
    const float px = FontPx(f);
    const float h = Px(20), padX = Px(8);
    const ImVec2 size(std::round(TextW(f, text, end) + padX * 2.0f), h);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    float top;
    if (baseOff * 2.0f + lineH >= h) {   // line is at least badge-tall (e.g. next to controls): centre on it
        top = std::round(p.y + baseOff + (lineH - h) * 0.5f);
        ImGui::Dummy(ImVec2(size.x, lineH));
    } else {                             // plain text line: the badge sets the line height
        top = p.y;
        ImGui::ItemSize(ImVec2(size.x, h), (h - lineH) * 0.5f);
        ImGui::ItemAdd(ImRect(p, ImVec2(p.x + size.x, p.y + h)), 0);
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(p.x, top), ImVec2(p.x + size.x, top + h), Col(Alpha(color, 0.16f)), RadiusSm());
    dl->AddText(f, px, ImVec2(p.x + padX, std::floor(top + (h - px) * 0.5f)), Col(Mix(color, kWhite, 0.12f)), text, end);
}

void Help(const char* text) {
    const float d = HelpW();
    const float lineH = ImGui::GetTextLineHeight();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImVec2 c(p.x + d * 0.5f, std::round(p.y + LineBaseOffset() + lineH * 0.5f));
    ImGui::Dummy(ImVec2(d, lineH));
    const bool hov = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec4 col = hov ? theme::Text() : theme::TextMuted();
    dl->AddCircle(c, d * 0.5f - 0.5f, Col(col), 0, std::max(1.0f, S(1.0f)));
    ImFont* sf = FontOr(theme::F().small);
    const float px = FontPx(sf) * 0.92f;
    const ImVec2 qs = sf->CalcTextSizeA(px, FLT_MAX, 0.0f, "?");
    dl->AddText(sf, px, ImVec2(std::round(c.x - qs.x * 0.5f), std::round(c.y - qs.y * 0.5f)), Col(col), "?");
    if (hov && ImGui::BeginTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 26.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

void KeyValue(const char* key, const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    const theme::Fonts& f = theme::F();
    ImFont* kf = FontOr(f.body);
    ImFont* vf = FontOr(f.mono);
    const float kpx = FontPx(kf), vpx = FontPx(vf);
    const float rowH = Px(20);
    const float availW = ImGui::GetContentRegionAvail().x;
    const float keyW = std::min(g_forms.empty() ? LabelW() : g_forms.back().labelW, availW * 0.45f);

    ImGui::PushID(key);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##kv", ImVec2(std::max(1.0f, availW), rowH));
    const bool hov = ImGui::IsItemHovered();
    const bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
    ImGui::PopID();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (hov) dl->AddRectFilled(ImVec2(p.x - Px(4), p.y - Px(2)), ImVec2(p.x + availW + Px(4), p.y + rowH + Px(2)),
                               Col(Alpha(theme::Surface2(), 0.8f)), RadiusSm());
    bool keyClipped = false;
    const std::string k = EndEllipsis(kf, key, nullptr, keyW - GapSm(), &keyClipped);
    const float ky = std::floor(p.y + (rowH - kpx) * 0.5f);
    dl->AddText(kf, kpx, ImVec2(p.x, ky), Col(theme::TextMuted()), k.c_str());
    // Long values (paths) are shortened in the middle so they never run past the panel edge.
    const std::string shown = MiddleEllipsis(vf, buf, availW - keyW);
    const bool truncated = shown.size() != std::strlen(buf);
    const float vy = std::round(ky + Ascent(kf) - Ascent(vf));
    dl->AddText(vf, vpx, ImVec2(p.x + keyW, vy), Col(theme::Text()), shown.c_str());

    if (hov) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (truncated || keyClipped) ImGui::SetTooltip("%s\n%s\nClick to copy", key, buf);
        else ImGui::SetTooltip("Click to copy");
    }
    if (clicked) {
        ImGui::SetClipboardText(buf);
        Toast(ToastKind::Info, "Copied %s", key);
    }
}

void EmptyState(const char* title, const char* body) {
    const float availW = ImGui::GetContentRegionAvail().x;
    const float x0 = ImGui::GetCursorPosX();
    ImGui::Dummy(ImVec2(0, Px(tok::kSpace8)));
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float r = Px(18);
    const ImVec2 c(std::round(p.x + availW * 0.5f), p.y + r);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddCircle(c, r, Col(theme::Border()), 0, Stroke());
    dl->AddCircle(c, r * 0.55f, Col(theme::Border()), 0, Stroke());
    dl->AddCircleFilled(c, S(2.5f), Col(theme::Accent()));
    ImGui::Dummy(ImVec2(0, r * 2.0f + Px(8)));
    CenteredWrapped(title, theme::F().heading, theme::Text(), x0, availW, availW);
    if (body && *body) {
        ImGui::Dummy(ImVec2(0, Px(2)));
        CenteredWrapped(body, theme::F().body, theme::TextMuted(), x0, availW, std::min(availW, Px(440)));
    }
    ImGui::Dummy(ImVec2(0, Px(tok::kSpace8)));
}

void BrandMark(float size) {
    if (size <= 0.0f) size = Px(20);
    const float lineH = ImGui::GetTextLineHeight();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float top = std::round(p.y + LineBaseOffset() + (lineH - size) * 0.5f);
    ImGui::Dummy(ImVec2(size, std::max(lineH, size)));
    DrawBrandMarkAt(ImGui::GetWindowDrawList(), ImVec2(p.x, std::max(p.y, top)), size);
}

// ------------------------------------------------------------------ icons

void DrawIcon(ImDrawList* dl, Icon icon, ImVec2 c, ImU32 color, float size) {
    const float s = size > 0.0f ? size : Px(tok::kIconBox);
    const float th = Stroke();
    auto line = [&](float x0, float y0, float x1, float y1) {
        dl->AddLine(ImVec2(c.x + x0 * s, c.y + y0 * s), ImVec2(c.x + x1 * s, c.y + y1 * s), color, th);
    };
    auto poly3 = [&](float x0, float y0, float x1, float y1, float x2, float y2) {
        const ImVec2 pts[3] = {ImVec2(c.x + x0 * s, c.y + y0 * s), ImVec2(c.x + x1 * s, c.y + y1 * s), ImVec2(c.x + x2 * s, c.y + y2 * s)};
        dl->AddPolyline(pts, 3, color, ImDrawFlags_None, th);
    };
    switch (icon) {
    case Icon::ChevronDown: poly3(-0.25f, -0.12f, 0.0f, 0.13f, 0.25f, -0.12f); break;
    case Icon::ChevronUp: poly3(-0.25f, 0.12f, 0.0f, -0.13f, 0.25f, 0.12f); break;
    case Icon::ChevronLeft: poly3(0.12f, -0.25f, -0.13f, 0.0f, 0.12f, 0.25f); break;
    case Icon::ChevronRight: poly3(-0.12f, -0.25f, 0.13f, 0.0f, -0.12f, 0.25f); break;
    case Icon::Close:
        line(-0.25f, -0.25f, 0.25f, 0.25f);
        line(-0.25f, 0.25f, 0.25f, -0.25f);
        break;
    case Icon::Check: poly3(-0.28f, 0.0f, -0.08f, 0.2f, 0.3f, -0.2f); break;
    case Icon::Plus:
        line(-0.28f, 0.0f, 0.28f, 0.0f);
        line(0.0f, -0.28f, 0.0f, 0.28f);
        break;
    case Icon::Minus: line(-0.28f, 0.0f, 0.28f, 0.0f); break;
    case Icon::Search:
        dl->AddCircle(ImVec2(c.x - 0.06f * s, c.y - 0.06f * s), 0.24f * s, color, 0, th);
        line(0.12f, 0.12f, 0.32f, 0.32f);
        break;
    case Icon::Info:
        dl->AddCircleFilled(ImVec2(c.x, c.y - 0.2f * s), th * 0.8f, color);
        line(0.0f, -0.04f, 0.0f, 0.26f);
        break;
    case Icon::Alert:
        line(0.0f, -0.26f, 0.0f, 0.06f);
        dl->AddCircleFilled(ImVec2(c.x, c.y + 0.22f * s), th * 0.8f, color);
        break;
    }
}

void IconInline(Icon icon, ImVec4 color) {
    const float s = Px(tok::kIconBox);
    const float lineH = ImGui::GetTextLineHeight();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImVec2 c(p.x + s * 0.5f, std::round(p.y + LineBaseOffset() + lineH * 0.5f));
    ImGui::Dummy(ImVec2(s, lineH));
    DrawIcon(ImGui::GetWindowDrawList(), icon, c, Col(color), s);
}

// ------------------------------------------------------------------ buttons

bool Button(const char* label, ButtonKind kind, ImVec2 size) {
    if (size.x == 0.0f) size.x = ButtonW(label);
    if (size.y == 0.0f) size.y = ControlH();
    int colors = 0, vars = 0;
    PushButtonColors(kind, colors, vars);
    const bool bold = kind == ButtonKind::Primary;
    if (bold) ImGui::PushFont(theme::F().bodyBold);
    const bool r = ImGui::Button(label, size);
    if (bold) ImGui::PopFont();
    if (vars) ImGui::PopStyleVar(vars);
    if (colors) ImGui::PopStyleColor(colors);
    return r;
}

bool PrimaryButton(const char* label, ImVec2 size) { return Button(label, ButtonKind::Primary, size); }
bool SecondaryButton(const char* label, ImVec2 size) { return Button(label, ButtonKind::Secondary, size); }

bool DangerButton(const char* label, const char* confirmText) {
    ImGui::PushID(label);
    const bool clicked = Button(label, ButtonKind::Danger);
    if (clicked) ImGui::OpenPopup("##confirm");
    bool confirmed = false;
    const std::string title(label, ImGui::FindRenderedTextEnd(label));
    if (BeginDialog("##confirm", title.c_str())) {
        DialogText(confirmText ? confirmText : "Are you sure?");
        const std::string confirmLabel = title + "##confirm_action";
        if (DialogActions(confirmLabel.c_str(), ButtonKind::Danger) == DialogResult::Confirm) confirmed = true;
        EndDialog();
    }
    ImGui::PopID();
    return confirmed;
}

void BeginButtonRow(int count, bool equal, bool alignRight) {
    ButtonRowState st;
    st.count = std::max(1, count);
    st.equal = equal;
    st.right = alignRight;
    st.w = equal ? EqualW(st.count) : 0.0f;
    if (alignRight) BeginRightGroup("##button_row");
    g_buttonRows.push_back(st);
}

bool RowButton(const char* label, ButtonKind kind) {
    if (g_buttonRows.empty()) return Button(label, kind);
    ButtonRowState& st = g_buttonRows.back();
    if (st.index++ > 0) SameRow();
    float wdt = st.equal ? st.w : 0.0f;
    // Equal rows: the last button absorbs the rounding remainder so the row ends exactly on the edge.
    if (st.equal && !st.right && st.index == st.count) wdt = std::max(st.w, ImGui::GetContentRegionAvail().x);
    return Button(label, kind, ImVec2(wdt, 0.0f));
}

void EndButtonRow() {
    if (g_buttonRows.empty()) return;
    const bool right = g_buttonRows.back().right;
    g_buttonRows.pop_back();
    if (right) EndRightGroup();
}

bool Segmented(const char* id, int* current, const char* const labels[], int count, bool equal) {
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    if (win->SkipItems || count <= 0) return false;
    const bool hasWidth = (GImGui->NextItemData.HasFlags & ImGuiNextItemDataFlags_HasWidth) != 0;
    const float padX = ImGui::GetStyle().FramePadding.x;
    std::vector<float> widths(static_cast<size_t>(count));
    float natural = 0.0f;
    for (int i = 0; i < count; ++i) {
        widths[static_cast<size_t>(i)] = std::max(ControlH(), LabelButtonW(labels[i]));
        natural += widths[static_cast<size_t>(i)];
    }
    float total = hasWidth ? ImGui::CalcItemWidth() : (equal ? ImGui::GetContentRegionAvail().x : natural);
    if (hasWidth) GImGui->NextItemData.HasFlags &= ~ImGuiNextItemDataFlags_HasWidth;
    if (equal || total != natural) {
        const float each = std::floor(total / static_cast<float>(count));
        const float widest = *std::max_element(widths.begin(), widths.end());
        if (widest > each && total >= natural) {
            // Equal segments would clip a long label but the labels fit side by side: share the spare
            // width equally instead (every label stays whole, the control still ends on the edge).
            const float extra = std::floor((total - natural) / static_cast<float>(count));
            float used = 0.0f;
            for (float& wv : widths) {
                wv = std::floor(wv + extra);
                used += wv;
            }
            widths.back() += std::floor(total) - used;
        } else {
            for (float& wv : widths) wv = each;
            widths.back() = std::floor(total) - each * static_cast<float>(count - 1);   // remainder: ends on the edge
        }
        total = std::floor(total);
    }
    const float h = ControlH();
    const ImVec2 p = win->DC.CursorPos;
    const ImRect bb(p, ImVec2(p.x + total, p.y + h));
    ImGui::ItemSize(bb, ImGui::GetStyle().FramePadding.y);
    if (!ImGui::ItemAdd(bb, 0)) return false;
    ImDrawList* dl = win->DrawList;
    dl->AddRectFilled(bb.Min, bb.Max, Col(theme::Surface2()), Radius());
    dl->AddRect(bb.Min, bb.Max, Col(theme::Border()), Radius());

    ImGui::PushID(id);
    bool changed = false;
    float x = p.x;
    const float inset = std::max(2.0f, Px(3));
    for (int i = 0; i < count; ++i) {
        const float wv = widths[static_cast<size_t>(i)];
        const ImRect sb(ImVec2(x, p.y), ImVec2(x + wv, p.y + h));
        const ImGuiID sid = ImGui::GetID(i);
        ImGui::ItemAdd(sb, sid, nullptr, ImGuiItemFlags_NoNav);
        bool hov = false, held = false;
        if (ImGui::ButtonBehavior(sb, sid, &hov, &held) && *current != i) {
            *current = i;
            changed = true;
        }
        const bool sel = *current == i;
        const ImRect ib(ImVec2(sb.Min.x + inset, sb.Min.y + inset), ImVec2(sb.Max.x - inset, sb.Max.y - inset));
        if (sel) {
            dl->AddRectFilled(ib.Min, ib.Max, Col(Alpha(theme::Accent(), 0.20f)), Radius() - inset * 0.5f);
            dl->AddRect(ib.Min, ib.Max, Col(Alpha(theme::Accent(), 0.55f)), Radius() - inset * 0.5f);
        } else if (hov) {
            dl->AddRectFilled(ib.Min, ib.Max, Col(Mix(theme::Surface2(), kWhite, 0.05f)), Radius() - inset * 0.5f);
        } else if (i > 0 && *current != i - 1) {
            const float dy = h * 0.28f;
            dl->AddLine(ImVec2(x, p.y + dy), ImVec2(x, p.y + h - dy), Col(theme::Border()));
        }
        ImFont* f = FontOr(sel ? theme::F().bodyBold : theme::F().body);
        const float px = FontPx(f);
        const char* end = ImGui::FindRenderedTextEnd(labels[i]);
        bool clipped = false;
        const std::string t = EndEllipsis(f, labels[i], end, wv - padX, &clipped);
        const float tw = TextW(f, t.c_str());
        const ImVec4 tc = sel ? Mix(theme::Accent(), kWhite, 0.25f) : (hov ? theme::Text() : Mix(theme::Text(), theme::TextMuted(), 0.4f));
        dl->AddText(f, px, ImVec2(std::round(sb.Min.x + (wv - tw) * 0.5f), std::floor(p.y + (h - px) * 0.5f)), Col(tc), t.c_str());
        if (hov && clipped) ImGui::SetTooltip("%.*s", static_cast<int>(end - labels[i]), labels[i]);
        x += wv;
    }
    ImGui::PopID();
    return changed;
}

// ------------------------------------------------------------------ inputs

bool Toggle(const char* label, bool* v) {
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    if (win->SkipItems) return false;
    const ImGuiStyle& style = ImGui::GetStyle();
    const ImGuiID id = win->GetID(label);
    const char* labelEnd = ImGui::FindRenderedTextEnd(label);
    const ImVec2 ls = ImGui::CalcTextSize(label, labelEnd);

    const float frameH = ControlH();
    const float trackH = std::round(S(18));
    const float trackW = std::round(S(32));
    const float totalW = trackW + (ls.x > 0.0f ? style.ItemInnerSpacing.x + ls.x : 0.0f);
    const ImVec2 pos = win->DC.CursorPos;
    const ImRect bb(pos, ImVec2(pos.x + totalW, pos.y + frameH));
    ImGui::ItemSize(bb, (frameH - ImGui::GetFontSize()) * 0.5f);
    if (!ImGui::ItemAdd(bb, id)) return false;

    bool hovered = false, held = false;
    const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);
    if (pressed) {
        *v = !*v;
        ImGui::MarkItemEdited(id);
    }

    // Animated knob position (0 = off, 1 = on) kept in window storage.
    float* t = win->StateStorage.GetFloatRef(id, *v ? 1.0f : 0.0f);
    const float target = *v ? 1.0f : 0.0f;
    const float step = ImGui::GetIO().DeltaTime * 9.0f;
    *t = (*t < target) ? std::min(target, *t + step) : std::max(target, *t - step);
    const float e = *t * *t * (3.0f - 2.0f * *t);

    ImDrawList* dl = win->DrawList;
    const ImVec2 tp(pos.x, pos.y + std::round((frameH - trackH) * 0.5f));
    const ImVec2 tq(tp.x + trackW, tp.y + trackH);
    ImVec4 offTrack = Mix(theme::Border(), kWhite, 0.04f);
    ImVec4 onTrack = theme::Accent();
    if (hovered) {
        offTrack = Mix(offTrack, kWhite, 0.08f);
        onTrack = Mix(onTrack, kWhite, 0.08f);
    }
    dl->AddRectFilled(tp, tq, Col(Mix(offTrack, onTrack, e)), trackH * 0.5f);
    const float kr = trackH * 0.5f - std::max(2.0f, S(3));
    const float kx = tp.x + trackH * 0.5f + e * (trackW - trackH);
    const ImVec4 knob = Mix(theme::TextMuted(), ImVec4(0.97f, 0.97f, 0.98f, 1.0f), e);
    dl->AddCircleFilled(ImVec2(kx, tp.y + trackH * 0.5f), kr, Col(knob));
    ImGui::RenderNavCursor(bb, id);

    if (ls.x > 0.0f) {
        const ImVec2 tpos(tq.x + style.ItemInnerSpacing.x, std::floor(pos.y + (frameH - ImGui::GetFontSize()) * 0.5f));
        ImGui::RenderText(tpos, label, labelEnd);
    }
    return pressed;
}

bool SearchBox(const char* id, char* buf, size_t bufSize, const char* hint) {
    const float width = ImGui::CalcItemWidth();   // honours SetNextItemWidth()
    const ImGuiStyle& st = ImGui::GetStyle();
    const float icon = Px(tok::kIconBox);
    const float inset = st.FramePadding.x;
    ImGui::PushID(id);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(std::round(inset + icon + Px(6)), st.FramePadding.y));
    ImGui::SetNextItemWidth(width);
    bool changed = ImGui::InputTextWithHint("##search", hint ? hint : "Search", buf, bufSize, ImGuiInputTextFlags_EscapeClearsAll);
    ImGui::PopStyleVar();
    const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
    const bool active = ImGui::IsItemActive();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float cy = std::round((mn.y + mx.y) * 0.5f);
    DrawIcon(dl, Icon::Search, ImVec2(mn.x + inset + icon * 0.5f, cy), Col(active ? theme::Text() : theme::TextMuted()), icon);

    if (buf[0] != '\0') {
        const ImVec2 xc(mx.x - inset - icon * 0.5f, cy);
        const float hit = icon * 0.75f;
        const bool hov = ImGui::IsMouseHoveringRect(ImVec2(xc.x - hit, mn.y), ImVec2(xc.x + hit, mx.y)) && ImGui::IsWindowHovered();
        DrawIcon(dl, Icon::Close, xc, Col(hov ? theme::Text() : theme::TextMuted()), icon * 0.85f);
        if (hov) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                buf[0] = '\0';
                changed = true;
                if (ImGui::IsItemActive()) ImGui::ClearActiveID();
            }
        }
    }
    ImGui::PopID();
    return changed;
}

bool InputMoney(const char* label, double* v) {
    return NumberField(label, v, -1, -DBL_MAX, DBL_MAX, NumStyle::Money, nullptr);
}

bool InputNumber(const char* id, double* v, int decimals, double min, double max) {
    return NumberField(id, v, std::clamp(decimals, 0, 9), min, max, NumStyle::Plain, nullptr);
}

bool InputInt(const char* id, int* v, int min, int max) {
    double d = *v;
    if (!NumberField(id, &d, 0, static_cast<double>(min), static_cast<double>(max), NumStyle::Plain, nullptr)) return false;
    const int nv = static_cast<int>(std::lround(d));
    if (nv == *v) return false;
    *v = nv;
    return true;
}

namespace {
// Slim track + knob. Returns true while the value changes.
bool SliderTrack(const char* id, double* v, double min, double max, int decimals, float width) {
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    const ImGuiID tid = ImGui::GetID(id);
    const float h = ControlH();
    const ImVec2 p = win->DC.CursorPos;
    const ImRect bb(p, ImVec2(p.x + width, p.y + h));
    ImGui::ItemSize(bb, ImGui::GetStyle().FramePadding.y);
    if (!ImGui::ItemAdd(bb, tid)) return false;
    bool hovered = false, held = false;
    ImGui::ButtonBehavior(bb, tid, &hovered, &held, ImGuiButtonFlags_PressedOnClick);
    const float knobR = std::round(S(7));
    const float x0 = bb.Min.x + knobR, x1 = bb.Max.x - knobR;
    const double range = max - min;
    bool changed = false;
    auto setValue = [&](double nv) {
        nv = std::clamp(nv, min, max);
        const double pw = std::pow(10.0, std::clamp(decimals, 0, 9));
        nv = std::round(nv * pw) / pw;
        if (nv != *v) {
            *v = nv;
            changed = true;
            ImGui::MarkItemEdited(tid);
        }
    };
    if (held && range > 0.0 && x1 > x0) {
        const double t = std::clamp(static_cast<double>((ImGui::GetIO().MousePos.x - x0) / (x1 - x0)), 0.0, 1.0);
        setValue(min + t * range);
    }
    if (ImGui::IsItemFocused() && range > 0.0) {
        const double step = std::max(std::pow(10.0, -std::clamp(decimals, 0, 9)), range / 100.0);
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) setValue(*v - step);
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) setValue(*v + step);
    }

    ImDrawList* dl = win->DrawList;
    const float cy = std::round(bb.Min.y + h * 0.5f);
    const float th = std::max(2.0f, std::round(S(4)));
    const float t = range > 0.0 ? static_cast<float>(std::clamp((*v - min) / range, 0.0, 1.0)) : 0.0f;
    const float origin = (min < 0.0 && max > 0.0) ? static_cast<float>((0.0 - min) / range) : 0.0f;   // bipolar ranges fill from 0
    const float kx = x0 + (x1 - x0) * t;
    const float ox = x0 + (x1 - x0) * origin;
    dl->AddRectFilled(ImVec2(x0, cy - th * 0.5f), ImVec2(x1, cy + th * 0.5f), Col(Mix(theme::Border(), kWhite, 0.06f)), th * 0.5f);
    dl->AddRectFilled(ImVec2(std::min(kx, ox), cy - th * 0.5f), ImVec2(std::max(kx, ox), cy + th * 0.5f), Col(theme::Accent()), th * 0.5f);
    if (origin > 0.0f) dl->AddLine(ImVec2(ox, cy - th * 1.5f), ImVec2(ox, cy + th * 1.5f), Col(theme::TextMuted()), 1.0f);
    const ImVec4 knob = held ? theme::Accent() : (hovered ? kWhite : ImVec4(0.90f, 0.91f, 0.93f, 1.0f));
    dl->AddCircleFilled(ImVec2(kx, cy), knobR, Col(knob));
    dl->AddCircle(ImVec2(kx, cy), knobR, Col(Alpha(theme::Bg(), 0.6f)), 0, 1.0f);
    ImGui::RenderNavCursor(bb, tid);
    return changed;
}

bool SliderImpl(const char* id, double* v, double min, double max, int decimals, NumStyle style, const char* suffix) {
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    if (win->SkipItems) return false;
    const float total = ImGui::CalcItemWidth();
    GImGui->NextItemData.HasFlags &= ~ImGuiNextItemDataFlags_HasWidth;
    float valueW = Px(tok::kValueW);
    const float gap = GapSm();
    const float trackW = total - valueW - gap;
    ImGui::PushID(id);
    bool changed = false;
    if (trackW >= Px(48)) {
        changed |= SliderTrack("##track", v, min, max, decimals, trackW);
        ImGui::SameLine(0.0f, gap);
    } else {
        valueW = total;
    }
    ImGui::SetNextItemWidth(valueW);
    changed |= NumberField("##value", v, decimals, min, max, style, suffix);
    ImGui::PopID();
    return changed;
}
} // namespace

bool Slider(const char* id, float* v, float min, float max, int decimals, bool showSign) {
    double d = *v;
    if (!SliderImpl(id, &d, min, max, std::clamp(decimals, 0, 9), showSign ? NumStyle::Signed : NumStyle::Plain, nullptr)) return false;
    *v = static_cast<float>(d);
    return true;
}

bool SliderInt(const char* id, int* v, int min, int max, const char* suffix) {
    double d = *v;
    if (!SliderImpl(id, &d, min, max, 0, NumStyle::Plain, suffix)) return false;
    const int nv = static_cast<int>(std::lround(d));
    if (nv == *v) return false;
    *v = nv;
    return true;
}

bool BeginCombo(const char* id, const char* preview, ImGuiComboFlags flags) {
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    if (win->SkipItems) return false;
    if (flags & ImGuiComboFlags_NoPreview) return ImGui::BeginCombo(id, preview, flags);   // icon-only combo: ImGui look
    flags &= ~ImGuiComboFlags_WidthFitPreview;
    const float wdt = ImGui::CalcItemWidth();
    const ImVec2 pos = win->DC.CursorPos;
    const float h = ImGui::GetFrameHeight();
    ImDrawList* dl = win->DrawList;
    const ImGuiStyle& st = ImGui::GetStyle();

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Px(4), Px(4)));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, Radius());
    const bool open = ImGui::BeginCombo(id, nullptr, flags | ImGuiComboFlags_NoArrowButton);
    ImGui::PopStyleVar(2);

    // Preview + chevron drawn into the owning window (the combo frame was just submitted there).
    if (pos.y + h >= win->ClipRect.Min.y && pos.y <= win->ClipRect.Max.y) {
        const float icon = Px(tok::kIconBox);
        const float chevX = pos.x + wdt - st.FramePadding.x - icon * 0.5f;
        const float cy = std::round(pos.y + h * 0.5f);
        DrawIcon(dl, open ? Icon::ChevronUp : Icon::ChevronDown, ImVec2(chevX, cy), Col(open ? theme::Text() : theme::TextMuted()), icon);
        if (preview && *preview) {
            ImFont* f = ImGui::GetFont();   // the owning window's font (the popup uses the same stack)
            const float px = ImGui::GetFontSize();
            bool clipped = false;
            const float maxW = wdt - st.FramePadding.x * 2.0f - icon - Px(4);
            const std::string t = EndEllipsis(f, preview, nullptr, maxW, &clipped);
            dl->AddText(f, px, ImVec2(pos.x + st.FramePadding.x, std::floor(pos.y + (h - px) * 0.5f)), Col(theme::Text()), t.c_str());
        }
    }
    return open;
}

void EndCombo() { ImGui::EndCombo(); }

bool ComboItem(const char* label, bool selected) {
    const float rowH = Px(28);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const char* end = ImGui::FindRenderedTextEnd(label);
    ImGui::PushID(label);
    const bool pressed = ImGui::Selectable("##item", selected, 0, ImVec2(0, rowH));
    ImGui::PopID();
    if (selected && ImGui::IsWindowAppearing()) ImGui::SetItemDefaultFocus();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float icon = Px(tok::kIconBox);
    const float right = ImGui::GetItemRectMax().x;
    const float padX = Px(8);
    ImFont* f = ImGui::GetFont();
    const float px = ImGui::GetFontSize();
    bool clipped = false;
    const std::string t = EndEllipsis(f, label, end, right - p.x - padX * 2.0f - icon, &clipped);
    dl->AddText(f, px, ImVec2(p.x + padX, std::floor(p.y + (rowH - px) * 0.5f)), Col(theme::Text()), t.c_str());
    if (selected) DrawIcon(dl, Icon::Check, ImVec2(right - padX - icon * 0.5f, std::round(p.y + rowH * 0.5f)), Col(theme::Accent()), icon);
    if (clipped && ImGui::IsItemHovered()) ImGui::SetTooltip("%.*s", static_cast<int>(end - label), label);
    return pressed;
}

bool Combo(const char* id, int* current, const char* const items[], int count) {
    const char* preview = (*current >= 0 && *current < count) ? items[*current] : "";
    bool changed = false;
    if (BeginCombo(id, preview)) {
        for (int i = 0; i < count; ++i) {
            ImGui::PushID(i);
            if (ComboItem(items[i], i == *current) && i != *current) {
                *current = i;
                changed = true;
            }
            ImGui::PopID();
        }
        EndCombo();
    }
    return changed;
}

void ProgressBar(float fraction, const char* text, ImVec4 color) {
    fraction = std::clamp(fraction, 0.0f, 1.0f);
    if (color.w <= 0.0f) color = theme::Accent();
    const float h = ControlH();
    const bool hasWidth = (GImGui->NextItemData.HasFlags & ImGuiNextItemDataFlags_HasWidth) != 0;
    const float availW = hasWidth ? ImGui::CalcItemWidth() : ImGui::GetContentRegionAvail().x;
    if (hasWidth) GImGui->NextItemData.HasFlags &= ~ImGuiNextItemDataFlags_HasWidth;
    const float tw = (text && *text) ? ImGui::CalcTextSize(text).x : 0.0f;
    const float barW = std::max(Px(48), availW - (tw > 0.0f ? tw + Gap() : 0.0f));
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::ItemSize(ImVec2(availW, h), ImGui::GetStyle().FramePadding.y);
    ImGui::ItemAdd(ImRect(p, ImVec2(p.x + availW, p.y + h)), 0);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float th = std::max(4.0f, Px(6));
    const float cy = std::round(p.y + h * 0.5f);
    dl->AddRectFilled(ImVec2(p.x, cy - th * 0.5f), ImVec2(p.x + barW, cy + th * 0.5f), Col(theme::Surface2()), th * 0.5f);
    if (fraction > 0.0f)
        dl->AddRectFilled(ImVec2(p.x, cy - th * 0.5f), ImVec2(p.x + std::max(th, barW * fraction), cy + th * 0.5f), Col(color), th * 0.5f);
    if (tw > 0.0f)
        dl->AddText(ImVec2(p.x + availW - tw, std::floor(p.y + (h - ImGui::GetFontSize()) * 0.5f)), Col(theme::TextMuted()), text);
}

// ------------------------------------------------------------------ forms

void BeginForm(const char* id, float actionW, float labelW) {
    FormState st;
    st.x0 = ImGui::GetCursorPosX();
    st.width = ImGui::GetContentRegionAvail().x;
    st.labelW = labelW > 0.0f ? labelW : std::min(LabelW(), std::floor(st.width * 0.4f));
    st.actionW = std::max(0.0f, actionW);
    ImGui::PushID(id);
    g_forms.push_back(st);
}

void FormRow(const char* label, const char* help) {
    if (g_forms.empty()) return;
    const FormState& st = g_forms.back();
    ImGui::SetCursorPosX(st.x0);
    ImGui::AlignTextToFramePadding();
    const bool hasHelp = help && *help;
    const float maxW = st.labelW - GapSm() - (hasHelp ? HelpW() + Px(6) : 0.0f);
    ImFont* f = FontOr(theme::F().body);
    const char* end = ImGui::FindRenderedTextEnd(label);
    bool clipped = false;
    const std::string t = EndEllipsis(f, label, end, std::max(Px(24), maxW), &clipped);
    const float tw = TextW(f, t.c_str());
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = ControlH();
    ImGui::Dummy(ImVec2(tw, h));
    if (clipped && ImGui::IsItemHovered()) ImGui::SetTooltip("%.*s", static_cast<int>(end - label), label);
    ImGui::GetWindowDrawList()->AddText(f, FontPx(f), ImVec2(p.x, std::floor(p.y + (h - FontPx(f)) * 0.5f)), Col(theme::Text()), t.c_str());
    if (hasHelp) {
        ImGui::SameLine(0.0f, Px(6));
        Help(help);
    }
    ImGui::SameLine(0.0f, 0.0f);
    ImGui::SetCursorPosX(st.x0 + st.labelW);
    const float valueW = st.width - st.labelW - (st.actionW > 0.0f ? st.actionW + GapSm() : 0.0f);
    ImGui::SetNextItemWidth(std::max(Px(48), valueW));
}

bool FormAction() {
    if (g_forms.empty()) return false;
    const FormState& st = g_forms.back();
    ImGui::SameLine(0.0f, 0.0f);
    ImGui::SetCursorPosX(st.x0 + st.width - st.actionW);
    ImGui::SetNextItemWidth(st.actionW);
    return true;
}

float FormActionW() { return g_forms.empty() ? 0.0f : g_forms.back().actionW; }

void FormText(const char* label, const char* value, ImVec4 color) {
    FormRow(label, nullptr);
    TextColoredU(color.w > 0.0f ? color : theme::Text(), value);
}

void EndForm() {
    if (!g_forms.empty()) g_forms.pop_back();
    ImGui::PopID();
}

// ------------------------------------------------------------------ tables

ImGuiTableFlags TableFlags() {
    return ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_PadOuterX | ImGuiTableFlags_SizingStretchProp |
           ImGuiTableFlags_NoSavedSettings;
}

bool BeginTable(const char* id, int columns, ImGuiTableFlags extraFlags, float height, bool dense) {
    ImGuiTableFlags flags = TableFlags() | extraFlags;
    if (height > 0.0f) flags |= ImGuiTableFlags_ScrollY;
    const float padY = Px(4);
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(Px(8), padY));
    if (!ImGui::BeginTable(id, columns, flags, ImVec2(0.0f, std::max(0.0f, height)))) {
        ImGui::PopStyleVar();
        return false;
    }
    if (height > 0.0f) ImGui::TableSetupScrollFreeze(0, 1);
    TableState st;
    st.id = ImGui::GetCurrentTable()->ID;
    st.cols = columns;
    st.dense = dense;
    st.rowH = dense ? Px(28) : ControlH() + padY * 2.0f;
    st.lineH = st.rowH - padY * 2.0f;
    g_tables.push_back(st);
    return true;
}

void TableColumn(const char* label, float width, Align align, ImGuiTableColumnFlags flags) {
    float weight = 1.0f;
    if (!(flags & (ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_WidthStretch))) {
        if (width > 0.0f) {
            flags |= ImGuiTableColumnFlags_WidthFixed;
            weight = width;
        } else {
            flags |= ImGuiTableColumnFlags_WidthStretch;
            weight = width < 0.0f ? -width : 1.0f;
        }
    } else if (width != 0.0f) {
        weight = std::fabs(width);
    }
    ImGui::TableSetupColumn(label, flags, weight);
    if (TableState* st = CurrentKitTable())
        if (st->setup < 64) st->align[st->setup++] = align;
}

void TableHeaders() {
    ImGuiTable* table = ImGui::GetCurrentTable();
    if (!table) return;
    const TableState* st = CurrentKitTable();
    const float headerH = st ? (st->dense ? Px(28) : ControlH()) : ImGui::TableGetHeaderRowHeight();
    ImGui::TableNextRow(ImGuiTableRowFlags_Headers, headerH);
    ImFont* f = FontOr(theme::F().small);
    const float px = FontPx(f);
    const float icon = Px(12);
    const int count = ImGui::TableGetColumnCount();
    for (int i = 0; i < count; ++i) {
        if (!ImGui::TableSetColumnIndex(i)) continue;
        const char* name = ImGui::TableGetColumnName(i);
        if (!name) name = "";
        const char* end = ImGui::FindRenderedTextEnd(name);
        const float x0 = ImGui::GetCursorScreenPos().x;
        const float avail = ImGui::GetContentRegionAvail().x;
        ImGui::PushID(i);
        ImGui::PushStyleColor(ImGuiCol_Text, kNone);   // hides ImGui's own sort triangle; drawn below
        ImGui::TableHeader("##header");
        ImGui::PopStyleColor();
        ImGui::PopID();
        const ImVec2 rmin = ImGui::GetItemRectMin(), rmax = ImGui::GetItemRectMax();
        const bool hovered = ImGui::IsItemHovered();
        const ImGuiTableColumn& col = table->Columns[i];
        const bool sortable = (table->Flags & ImGuiTableFlags_Sortable) && !(col.Flags & ImGuiTableColumnFlags_NoSort);
        const bool sorted = sortable && col.SortOrder != -1;
        const float iconW = sorted ? icon + Px(4) : 0.0f;
        bool clipped = false;
        const std::string t = EndEllipsis(f, name, end, std::max(0.0f, avail - iconW), &clipped);
        const float tw = TextW(f, t.c_str());
        const Align al = st && i < 64 ? st->align[i] : Align::Left;
        float tx = x0;
        if (al == Align::Right) tx = x0 + avail - tw;
        else if (al == Align::Center) tx = x0 + (avail - tw - iconW) * 0.5f;
        const float cy = std::round((rmin.y + rmax.y) * 0.5f);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImU32 tc = Col(sorted ? theme::Text() : theme::TextMuted());
        dl->AddText(f, px, ImVec2(std::round(tx), std::floor(cy - px * 0.5f)), tc, t.c_str());
        if (sorted) {
            const float ix = al == Align::Right ? tx - Px(4) - icon * 0.5f : tx + tw + Px(4) + icon * 0.5f;
            DrawIcon(dl, col.SortDirection == ImGuiSortDirection_Ascending ? Icon::ChevronUp : Icon::ChevronDown, ImVec2(ix, cy), tc, icon);
        }
        if (clipped && hovered) ImGui::SetTooltip("%.*s", static_cast<int>(end - name), name);
    }
}

void TableRow() {
    const TableState* st = CurrentKitTable();
    ImGui::TableNextRow(0, st ? st->rowH : ControlH() + ImGui::GetStyle().CellPadding.y * 2.0f);
}

namespace {
void CellTextImpl(const char* text, ImVec4 color, ImFont* font) {
    const TableState* st = CurrentKitTable();
    font = FontOr(font);
    const float px = FontPx(font);
    const float lineH = st ? st->lineH : ImGui::GetTextLineHeight();   // raw ImGui tables: plain text line
    const char* end = ImGui::FindRenderedTextEnd(text);
    const float availW = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    bool clipped = false;
    const std::string t = EndEllipsis(font, text, end, availW, &clipped);
    const float tw = TextW(font, t.c_str());
    const Align al = ColumnAlign();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    float x = p.x;
    if (al == Align::Right) x = p.x + availW - tw;
    else if (al == Align::Center) x = p.x + (availW - tw) * 0.5f;
    x = std::round(std::max(p.x, x));
    ImGui::SetCursorScreenPos(ImVec2(x, p.y));
    ImGui::Dummy(ImVec2(std::max(1.0f, tw), lineH));
    if (clipped && ImGui::IsItemHovered()) ImGui::SetTooltip("%.*s", static_cast<int>(end - text), text);
    // Every cell shares the body font's baseline, so mono numbers line up with text in other columns.
    ImFont* body = FontOr(theme::F().body);
    const float bodyTop = std::floor(p.y + (lineH - FontPx(body)) * 0.5f);
    const float y = std::round(bodyTop + Ascent(body) - Ascent(font));
    ImGui::GetWindowDrawList()->AddText(font, px, ImVec2(x, y), Col(color.w > 0.0f ? color : theme::Text()), t.c_str());
}
} // namespace

void CellText(const char* text, ImVec4 color) { CellTextImpl(text, color, theme::F().body); }
void CellMono(const char* text, ImVec4 color) { CellTextImpl(text, color, theme::F().mono); }

bool CellInputNumber(const char* id, double* v, int decimals, double min, double max) {
    ImGui::SetNextItemWidth(-FLT_MIN);
    return InputNumber(id, v, decimals, min, max);
}

void EndTable() {
    ImGui::EndTable();
    if (!g_tables.empty()) g_tables.pop_back();
    ImGui::PopStyleVar();
}

// ------------------------------------------------------------------ dialogs

bool BeginDialog(const char* id, const char* title, float width) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(width > 0.0f ? width : Px(440), 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Px(tok::kSpace6), Px(tok::kSpace6)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, Radius());
    ImGui::PushStyleColor(ImGuiCol_PopupBg, theme::Surface());
    ImGui::PushStyleColor(ImGuiCol_Border, Mix(theme::Border(), kWhite, 0.04f));
    const bool open = ImGui::BeginPopupModal(id, nullptr,
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
    if (open && title && *title) {
        ImGui::PushFont(theme::F().heading);
        ImGui::TextUnformatted(title, ImGui::FindRenderedTextEnd(title));
        ImGui::PopFont();
        VSpace(GapSm());
    }
    return open;
}

void DialogText(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, theme::TextMuted());
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

DialogResult DialogActions(const char* confirmLabel, ButtonKind kind, const char* cancelLabel) {
    VSpace(Px(tok::kSpace6));
    const float wCancel = ButtonW(cancelLabel);
    const float wConfirm = std::max(ButtonW(confirmLabel), Px(96));
    AlignRight(wCancel + GapSm() + wConfirm);
    DialogResult r = DialogResult::None;
    if (Button(cancelLabel, ButtonKind::Secondary, ImVec2(wCancel, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) r = DialogResult::Cancel;
    ImGui::SetItemDefaultFocus();
    SameRow();
    const bool ok = kind == ButtonKind::Danger ? FilledDanger(confirmLabel, ImVec2(wConfirm, ControlH()))
                                               : Button(confirmLabel, kind, ImVec2(wConfirm, 0.0f));
    if (ok) r = DialogResult::Confirm;
    if (r != DialogResult::None) ImGui::CloseCurrentPopup();
    return r;
}

void EndDialog() { ImGui::EndPopup(); }

// ------------------------------------------------------------------ formatting

double NormZero(double v, int decimals) {
    decimals = std::clamp(decimals, 0, 9);
    if (!std::isfinite(v)) return v;
    const double half = 0.5 * std::pow(10.0, -decimals);
    return std::fabs(v) < half ? 0.0 : v;
}

std::string Money(double v) {
    if (!std::isfinite(v)) return "$?";
    const double a = std::fabs(v);
    struct Unit { double div; const char* suffix; int decimals; };
    static constexpr Unit kUnits[] = {{1e12, "T", 2}, {1e9, "B", 2}, {1e6, "M", 2}, {1e3, "K", 1}};
    char buf[64];
    for (const Unit& u : kUnits) {
        const double scaled = a / u.div;
        const double p = std::pow(10.0, u.decimals);
        if (std::round(scaled * p) / p >= 1.0) {
            std::snprintf(buf, sizeof(buf), "%s$%.*f%s", v < 0 ? "-" : "", u.decimals, scaled, u.suffix);
            return buf;
        }
    }
    const bool neg = v < 0 && std::round(a) != 0.0;
    std::snprintf(buf, sizeof(buf), "%s$%.0f", neg ? "-" : "", a);
    return buf;
}

std::string Number(double v, int decimals) {
    if (std::isnan(v)) return "n/a";
    if (std::isinf(v)) return v < 0 ? "-inf" : "inf";
    decimals = std::clamp(decimals, 0, 9);
    char buf[400];
    std::snprintf(buf, sizeof(buf), "%.*f", decimals, std::fabs(v));
    const bool neg = v < 0 && std::strtod(buf, nullptr) != 0.0;
    const char* dot = std::strchr(buf, '.');
    const size_t intLen = dot ? static_cast<size_t>(dot - buf) : std::strlen(buf);
    std::string out;
    out.reserve(intLen + intLen / 3 + 16);
    if (neg) out.push_back('-');
    for (size_t i = 0; i < intLen; ++i) {
        out.push_back(buf[i]);
        const size_t left = intLen - i - 1;
        if (left > 0 && left % 3 == 0) out.push_back(',');
    }
    if (dot) out.append(dot);
    return out;
}

std::string Fixed(double v, int decimals) { return Number(NormZero(v, decimals), decimals); }

std::string Signed(double v, int decimals) {
    const double n = NormZero(v, decimals);
    std::string s = Number(n, decimals);
    if (n > 0.0) s.insert(s.begin(), '+');
    return s;
}

std::string Percent(double v01, int decimals) { return Number(NormZero(v01 * 100.0, decimals), decimals) + "%"; }

std::string Hex(uint64_t v) {
    char buf[24];
    std::snprintf(buf, sizeof(buf), "0x%llX", static_cast<unsigned long long>(v));
    return buf;
}

} // namespace sc::ui::w
