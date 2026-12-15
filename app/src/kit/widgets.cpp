// Widget kit: the small, consistent building blocks of the trainer window. See kit.h.
#include "imgui_internal.h"
#include "kit/kit.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace paradox::ui::w {
namespace {

float S(float v) { return v * theme::Scale(); }
const ImVec4 kWhite(1, 1, 1, 1);
const ImVec4 kNone(0, 0, 0, 0);

ImFont* FontOr(ImFont* f) { return f ? f : ImGui::GetFont(); }
float Ascent(ImFont* f)
{
    f = FontOr(f);
    return f->Ascent * FontPx(f) / f->FontSize;
}

std::string EllipsisFor(ImFont* f)
{
    f = FontOr(f);
    if (f->EllipsisCharCount == 1 && f->EllipsisChar) {
        char buf[5] = {};
        ImTextCharToUtf8(buf, f->EllipsisChar);
        return buf;
    }
    return "...";
}

bool IsCont(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }

void TitleItem(const char* title, const char* hint, float height)
{
    const theme::Fonts& f = theme::F();
    ImFont* tf = FontOr(f.bodyBold);
    ImFont* hf = FontOr(f.smallText);
    const float tpx = FontPx(tf), hpx = FontPx(hf);
    const float tw = TextW(tf, title);
    const bool hasHint = hint && *hint;
    const float hw = hasHint ? TextW(hf, hint) : 0.0f;
    const float total = tw + (hasHint ? GapSm() + hw : 0.0f);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(total, height));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float ty = std::floor(p.y + (height - tpx) * 0.5f);
    dl->AddText(tf, tpx, ImVec2(p.x, ty), Col(theme::Text()), title);
    if (hasHint) {
        const float baseline = ty + Ascent(tf);
        dl->AddText(hf, hpx, ImVec2(p.x + tw + GapSm(), std::round(baseline - Ascent(hf))), Col(theme::TextMuted()), hint);
    }
}

void PushButtonColors(ButtonKind kind, int& colors)
{
    colors = 0;
    switch (kind) {
    case ButtonKind::Primary: {
        const ImVec4 a = theme::AccentFill();
        ImGui::PushStyleColor(ImGuiCol_Button, kNone);   // Button() draws the fill itself
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kNone);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, kNone);
        ImGui::PushStyleColor(ImGuiCol_Text, theme::AccentInk());
        ImGui::PushStyleColor(ImGuiCol_Border, Mix(a, kWhite, 0.12f));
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
        ImGui::PushStyleColor(ImGuiCol_Border, Alpha(kWhite, 0.12f));
        colors = 1;
        break;
    case ButtonKind::Soft: {
        // The action on a row (Apply, Save): a neutral button with a bold label.
        ImGui::PushStyleColor(ImGuiCol_Button, Mix(theme::Surface2(), kWhite, 0.02f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Mix(theme::Surface2(), kWhite, 0.08f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, Mix(theme::Surface2(), kWhite, 0.01f));
        ImGui::PushStyleColor(ImGuiCol_Text, theme::Text());
        ImGui::PushStyleColor(ImGuiCol_Border, Alpha(kWhite, 0.14f));
        colors = 5;
        break;
    }
    }
}

const ImVec4 kShadowDark(0.0f, 0.0f, 0.0f, 1.0f);

}  // namespace

// ------------------------------------------------------------------ tokens
float Px(float logical) { return std::round(logical * theme::Scale()); }
float ControlH() { return Px(tok::kControlH); }
float Pad() { return Px(tok::kCardPad); }
float Gap() { return Px(tok::kCardGap); }
float GapSm() { return Px(tok::kRowGap); }
float Radius() { return Px(tok::kRadius); }
float RadiusSm() { return Px(tok::kRadiusSm); }
float RadiusCard() { return Px(tok::kRadiusCard); }
float RadiusShell() { return Px(tok::kRadiusShell); }
float Stroke() { return std::max(1.0f, S(tok::kStroke)); }

// ------------------------------------------------------------------ colours / text
ImVec4 Alpha(ImVec4 c, float a)
{
    c.w *= a;
    return c;
}
ImVec4 Mix(ImVec4 a, ImVec4 b, float t)
{
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}
ImU32 Col(ImVec4 c) { return ImGui::GetColorU32(c); }

float FontPx(ImFont* f)
{
    if (!f) return ImGui::GetFontSize();
    return f->FontSize * ImGui::GetIO().FontGlobalScale;
}

float TextW(ImFont* f, const char* text, const char* end)
{
    f = FontOr(f);
    return f->CalcTextSizeA(FontPx(f), FLT_MAX, 0.0f, text, end).x;
}

float StatusTiles(ImVec2 pos, float width, const std::vector<StatusTile>& tiles, int* clicked)
{
    if (clicked) *clicked = -1;
    const int n = static_cast<int>(tiles.size());
    if (n == 0) return 0.0f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* f = FontOr(theme::F().smallText);
    const float px = FontPx(f);
    const float tileH = Px(40), padX = Px(12), gapIn = Px(8), gap = GapSm();
    int cols = std::clamp(static_cast<int>((width + gap) / (Px(176) + gap)), 1, n);
    const int rows = (n + cols - 1) / cols;
    cols = (n + rows - 1) / rows;
    for (int i = 0; i < n; ++i) {
        const StatusTile& t = tiles[static_cast<size_t>(i)];
        const float c = static_cast<float>(i % cols), fcols = static_cast<float>(cols);
        // Edges come from the exact fractions, so the row ends on the right edge.
        const float x = std::round(pos.x + (width + gap) * c / fcols);
        const float x1 = std::round(pos.x + (width + gap) * (c + 1.0f) / fcols - gap);
        const float y = pos.y + static_cast<float>(i / cols) * (tileH + gap);
        ImGui::SetCursorScreenPos(ImVec2(x, y));
        ImGui::PushID(t.id.c_str());
        ImGui::InvisibleButton("##tile", ImVec2(x1 - x, tileH));
        ImGui::PopID();
        const bool hov = ImGui::IsItemHovered();
        if (t.clickable && ImGui::IsItemClicked() && clicked) *clicked = i;
        const ImVec2 a(x, y), b(x1, y + tileH);
        const bool lift = hov && t.clickable;
        dl->AddRectFilled(a, b, Col(Alpha(theme::Surface(), lift ? 0.86f : 0.72f)), Radius());
        dl->AddRect(a, b, Col(Alpha(kWhite, lift ? 0.14f : 0.08f)), Radius());
        StatusDot(dl, ImVec2(x + padX + Px(4), y + tileH * 0.5f), t.dot);
        const float ty = std::floor(y + (tileH - px) * 0.5f);
        const float lx = x + padX + Px(8) + gapIn;
        const float lw = TextW(f, t.label.c_str());
        dl->AddText(f, px, ImVec2(lx, ty), Col(theme::TextMuted()), t.label.c_str());
        const float vx0 = lx + lw + Px(12), vmax = b.x - padX - vx0;
        const float vw = TextW(f, t.value.c_str());
        bool cut = false;
        if (vw <= vmax) dl->AddText(f, px, ImVec2(std::round(b.x - padX - vw), ty), Col(theme::Text()), t.value.c_str());
        else cut = DrawTextFit(dl, f, ImVec2(vx0, ty), theme::Text(), t.value.c_str(), vmax);
        if (hov) {
            if (t.clickable) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            const std::string tip = cut ? t.value + (t.tip.empty() ? "" : "\n" + t.tip) : t.tip;
            if (!tip.empty()) Tooltip(tip.c_str());
        }
    }
    return static_cast<float>(rows) * tileH + static_cast<float>(rows - 1) * gap;
}

void FooterBar(ImDrawList* dl, ImVec2 a, ImVec2 b)
{
    // A strip along the bottom of a panel: the panel's own fill, with a hairline above.
    FadeLine(dl, a.x, b.x, a.y + 0.5f, Col(Alpha(kWhite, 0.07f)));
}

bool FooterStatus(const char* id, ImVec2 o, float height, float maxW, ImVec4 dot, const char* name, const char* detail, bool clickable, bool* hovered)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* f = FontOr(theme::F().smallText);
    const float px = FontPx(f);
    const bool hasName = name && name[0], hasDetail = detail && detail[0];
    const float padX = Px(16), dotW = Px(8), gap = Px(8), rule = Px(12);
    const float nameW = hasName ? TextW(f, name) : 0.0f;
    float w = padX + dotW + gap + nameW + (hasName && hasDetail ? rule * 2.0f + 1.0f : 0.0f) + (hasDetail ? TextW(f, detail) : 0.0f) + padX;
    w = std::min(std::ceil(w), std::max(Px(80), maxW));
    ImGui::SetCursorScreenPos(o);
    ImGui::InvisibleButton(id, ImVec2(w, height));
    const bool hov = ImGui::IsItemHovered();
    const bool clicked = clickable && ImGui::IsItemClicked();
    if (hovered) *hovered = hov;
    if (clickable) {
        // A quiet segment of the bar; it lifts a step under the pointer.
        dl->AddRectFilled(ImVec2(o.x, o.y + 1.0f), ImVec2(o.x + w, o.y + height), Col(Alpha(theme::Surface2(), hov ? 1.0f : 0.55f)));
        FadeLineV(dl, o.x + w - 0.5f, o.y + 1.0f, o.y + height, Col(Alpha(kWhite, 0.07f)));
        if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    const float cy = o.y + height * 0.5f;
    const float ty = std::floor(o.y + (height - px) * 0.5f);
    StatusDot(dl, ImVec2(o.x + padX + dotW * 0.5f, cy), dot);
    float x = o.x + padX + dotW + gap;
    const float right = o.x + w - padX;
    if (hasName) {
        DrawTextFit(dl, f, ImVec2(x, ty), theme::Text(), name, right - x);
        x += nameW;
        if (hasDetail && x + rule * 2.0f < right) {
            const float rx = std::round(x + rule) + 0.5f;
            dl->AddLine(ImVec2(rx, std::round(cy - Px(6))), ImVec2(rx, std::round(cy + Px(6))), Col(Alpha(kWhite, 0.14f)));
            x += rule * 2.0f + 1.0f;
        }
    }
    if (hasDetail && x < right) DrawTextFit(dl, f, ImVec2(x, ty), theme::TextMuted(), detail, right - x);
    return clicked;
}

float DrawCredit(ImDrawList* dl, ImFont* f, float px, ImVec2 rightTop)
{
    f = FontOr(f);
    const char* version = "v" PARADOX_APP_VERSION;
    const float vw = f->CalcTextSizeA(px, FLT_MAX, 0.0f, version).x;
    const float cw = f->CalcTextSizeA(px, FLT_MAX, 0.0f, kAppCredit).x;
    const float gap = Px(10);
    dl->AddText(f, px, ImVec2(rightTop.x - vw, rightTop.y), Col(theme::TextDim()), version);
    dl->AddText(f, px, ImVec2(rightTop.x - vw - gap - cw, rightTop.y), Col(theme::TextMuted()), kAppCredit);
    return std::ceil(vw + gap + cw);
}

float CreditW(ImFont* f, float px)
{
    f = FontOr(f);
    return std::ceil(f->CalcTextSizeA(px, FLT_MAX, 0.0f, "v" PARADOX_APP_VERSION).x + Px(10) + f->CalcTextSizeA(px, FLT_MAX, 0.0f, kAppCredit).x);
}

std::string EndEllipsis(ImFont* f, const char* text, float maxW, bool* clipped)
{
    f = FontOr(f);
    const char* end = text + std::strlen(text);
    if (clipped) *clipped = false;
    if (TextW(f, text, end) <= maxW) return std::string(text, end);
    if (clipped) *clipped = true;
    const std::string ell = EllipsisFor(f);
    const float budget = maxW - TextW(f, ell.c_str());
    const char* p = end;
    while (p > text && TextW(f, text, p) > budget) {
        do --p;
        while (p > text && IsCont(*p));
    }
    while (p > text && p[-1] == ' ') --p;
    return std::string(text, p) + ell;
}

std::string MiddleEllipsis(ImFont* f, const char* text, float maxW)
{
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
            do ++nt;
            while (nt < len - head && IsCont(text[len - nt]));
        } else {
            do ++nh;
            while (nh < len - tail && IsCont(text[nh]));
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

bool DrawTextFit(ImDrawList* dl, ImFont* f, ImVec2 pos, ImVec4 color, const char* text, float maxW)
{
    f = FontOr(f);
    bool clipped = false;
    const std::string t = EndEllipsis(f, text, std::max(0.0f, maxW), &clipped);
    dl->AddText(f, FontPx(f), ImVec2(std::round(pos.x), std::round(pos.y)), Col(color), t.c_str());
    return clipped;
}

void Tooltip(const char* text)
{
    if (!text || !*text) return;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Px(12), Px(8)));
    if (ImGui::BeginTooltip()) {
        const ImVec2 tp = ImGui::GetWindowPos(), ts = ImGui::GetWindowSize();
        if (ts.x > Px(24)) FloatShadow(ImGui::GetWindowDrawList(), tp, ImVec2(tp.x + ts.x, tp.y + ts.y), ImGui::GetStyle().PopupRounding);
        ImGui::PushTextWrapPos(Px(380));
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
    ImGui::PopStyleVar();
}

// ------------------------------------------------------------------ depth
void RaisedShadow(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius, float depth)
{
    // A soft neutral shadow straight below: dark only, wider and fainter the further out. There
    // is no light twin on the other side and nothing is pressed in (that pair is what reads as
    // neumorphism). Cards (depth 0.8) sit on a short one, covers and banners on a longer one.
    if (depth <= 0.0f) return;
    const float d = std::max(1.0f, S(10.0f) * depth);
    const int layers = 6;
    for (int i = 0; i < layers; ++i) {
        const float k = static_cast<float>(layers - i) / static_cast<float>(layers);   // 1 .. 1/6
        const float off = d * k * 0.70f, grow = d * k * 0.55f;
        dl->AddRectFilled(ImVec2(a.x - grow, a.y + off - grow * 0.6f), ImVec2(b.x + grow, b.y + off + grow), Col(Alpha(kShadowDark, 0.05f + 0.022f * static_cast<float>(i))),
                          radius + grow);
    }
    // The contact line right under the edge.
    dl->AddRectFilled(ImVec2(a.x, a.y + S(1.0f)), ImVec2(b.x, b.y + S(1.0f)), Col(Alpha(kShadowDark, 0.40f)), radius);
}

void Reflection(ImDrawList* dl, ImTextureID tex, ImVec2 a, ImVec2 b, ImVec2 uv0, ImVec2 uv1, float rounding, float height, float alpha)
{
    const float full = b.y - a.y;
    if (full < 2.0f || height < 2.0f) return;
    const float h = std::min(height, full);
    const float gap = S(2.0f);
    const ImVec2 ra(a.x, b.y + gap), rb(b.x, b.y + gap + h);
    // Upside down: the row just under the picture shows the picture's last row.
    const float vNear = uv1.y, vFar = uv1.y - (uv1.y - uv0.y) * (h / full);
    const int v0 = dl->VtxBuffer.Size;
    dl->AddImageRounded(tex, ra, rb, ImVec2(uv0.x, vNear), ImVec2(uv1.x, vFar), IM_COL32_WHITE, rounding, ImDrawFlags_RoundCornersTop);
    const float k = alpha * ImGui::GetStyle().Alpha;
    for (int i = v0; i < dl->VtxBuffer.Size; ++i) {
        const float t = std::clamp((dl->VtxBuffer[i].pos.y - ra.y) / h, 0.0f, 1.0f);
        dl->VtxBuffer[i].col = IM_COL32(255, 255, 255, static_cast<int>(255.0f * k * (1.0f - t)));
    }
}

void FloatShadow(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius)
{
    // For a popup, whose own background is already in its draw list: rings outside the edge
    // only, each a little lower and fainter than the one inside it.
    dl->PushClipRectFullScreen();
    const float t = S(4.0f), step = S(3.0f);
    const int rings = 8;
    for (int i = 0; i < rings; ++i) {
        const float g = t * 0.5f + step * static_cast<float>(i);
        const float off = std::max(0.0f, g * 0.5f - t * 0.25f);
        const float k = 1.0f - static_cast<float>(i) / static_cast<float>(rings);
        dl->AddRect(ImVec2(a.x - g, a.y - g + off), ImVec2(b.x + g, b.y + g + off), Col(Alpha(kShadowDark, 0.24f * k * k)), radius + g, 0, t + 1.0f);
    }
    dl->PopClipRect();
}

void RaisedPanel(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius, ImVec4 fill, float depth)
{
    RaisedShadow(dl, a, b, radius, depth);
    dl->AddRectFilled(a, b, Col(fill), radius);
    FadeOutline(dl, a, b, radius, Col(Alpha(kWhite, 0.13f)), Col(Alpha(kWhite, 0.05f)));
}

void InsetEdges(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius)
{
    // A field is a step darker than its card, with one crisp hairline around it. No bevel.
    dl->AddRect(a, b, Col(Alpha(kWhite, 0.10f)), radius);
}

void InsetField(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius)
{
    dl->AddRectFilled(a, b, Col(Alpha(theme::Inset(), 0.90f)), radius);
    InsetEdges(dl, a, b, radius);
}

void InsetItem()
{
    InsetEdges(ImGui::GetWindowDrawList(), ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), ImGui::GetStyle().FrameRounding);
}

void GlassPanel(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius, float alpha, ImDrawFlags corners)
{
    // Nearly solid, as a card: a little of what is behind still comes through.
    dl->AddRectFilled(a, b, Col(Alpha(theme::Surface(), std::min(1.0f, 0.62f + alpha * 0.36f))), radius, corners);
    dl->AddRect(a, b, Col(Alpha(kWhite, 0.10f)), radius, corners);
}

void GlassSheen(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius)
{
    // A light line just inside the top edge, fading out towards both ends.
    const float y = a.y + 1.0f;
    const float x0 = a.x + radius, x1 = b.x - radius;
    if (x1 <= x0) return;
    const float mid = std::round((x0 + x1) * 0.5f);
    const ImU32 none = Col(Alpha(theme::Sky(), 0.0f)), lit = Col(Alpha(theme::Sky(), 0.0f));   // matte: no lit edge
    dl->AddRectFilledMultiColor(ImVec2(x0, y), ImVec2(mid, y + 1.0f), none, lit, lit, none);
    dl->AddRectFilledMultiColor(ImVec2(mid, y), ImVec2(x1, y + 1.0f), lit, none, none, lit);
}

void GlassBar(ImDrawList* dl, ImVec2 a, ImVec2 b)
{
    // A strip along the top of a panel: the panel's own fill, with a hairline below.
    FadeLine(dl, a.x, b.x, b.y - 0.5f, Col(Alpha(kWhite, 0.07f)));
}

namespace {
double g_motion = 0.0;
}
void AdvanceMotion(float dt, bool enabled)
{
    if (enabled && dt > 0.0f) g_motion += std::min(dt, 0.1f);
}
void PinMotion(double seconds) { g_motion = seconds; }
double MotionTime() { return g_motion; }

void Backdrop(ImDrawList* dl, ImVec2 a, ImVec2 b, float strength)
{
    const float W = b.x - a.x, H = b.y - a.y;
    if (W <= 0.0f || H <= 0.0f) return;
    const ImU32 top = Col(theme::BgLift()), bottom = Col(theme::BgDeep());
    dl->AddRectFilledMultiColor(a, b, top, top, bottom, bottom);
    // Soft blue lights on slow, unequal loops (43 to 71 s), so the picture never quite repeats.
    struct Light {
        ImVec4 col;
        float cx, cy;      // home, as a fraction of the area
        float dx, dy;      // how far it drifts
        float r;           // radius, as a fraction of the longer side
        float period, phase, alpha;
    };
    const Light lights[] = {
        {ImVec4(0.239f, 0.482f, 1.000f, 1.0f), 0.86f, 0.02f, 0.10f, 0.09f, 0.62f, 53.0f, 0.0f, 0.15f},   // blue, top right
        {ImVec4(0.498f, 0.714f, 1.000f, 1.0f), 0.12f, 0.94f, 0.11f, 0.10f, 0.58f, 67.0f, 2.1f, 0.08f},   // sky blue, bottom left
        {ImVec4(0.239f, 0.482f, 1.000f, 1.0f), 0.52f, 0.58f, 0.18f, 0.14f, 0.42f, 43.0f, 4.0f, 0.04f},   // blue, wandering
        {ImVec4(0.498f, 0.714f, 1.000f, 1.0f), 0.98f, 0.96f, 0.07f, 0.09f, 0.40f, 71.0f, 1.0f, 0.04f},   // sky blue, bottom right
    };
    const float R = std::max(W, H);
    const float t = static_cast<float>(g_motion);
    dl->PushClipRect(a, b, true);
    for (const Light& l : lights) {
        const float ang = t / l.period * 6.2831853f + l.phase;
        const ImVec2 c(a.x + (l.cx + l.dx * std::sin(ang)) * W, a.y + (l.cy + l.dy * std::cos(ang * 0.83f + l.phase)) * H);
        const float r = l.r * R * (1.0f + 0.07f * std::sin(ang * 1.31f));
        RadialGlow(dl, c, r, Col(Alpha(l.col, l.alpha * strength)), Col(Alpha(l.col, 0.0f)), 48);
    }
    dl->PopClipRect();
}

// ---------------------------------------------------------------- the window's shell
namespace {
ImVec2 g_shellBackA, g_shellBackB;   // where ShellBackdrop was last drawn (for ShellCorners)
ImVec2 g_shellPanels[2][2];          // the panels it laid shadows for
int g_shellPanelCount = 0;

// What shows between and around the panels: the lit backdrop under a wash of navy, bluer and a
// step brighter than the panels' near-black, so they stand off it.
void PaintShellBackdrop(ImDrawList* dl, ImVec2 a, ImVec2 b)
{
    Backdrop(dl, a, b, 2.0f);
    const ImVec4 navy(0x16 / 255.0f, 0x30 / 255.0f, 0x5A / 255.0f, 1.0f);
    dl->AddRectFilledMultiColor(a, b, Col(Alpha(navy, 0.50f)), Col(Alpha(navy, 0.50f)), Col(Alpha(navy, 0.30f)), Col(Alpha(navy, 0.30f)));
    // Each panel stands in a soft shadow, so its edge fades into the backdrop.
    const float r = RadiusShell();
    const int layers = 7;
    for (int p = 0; p < g_shellPanelCount; ++p) {
        const ImVec2 pa = g_shellPanels[p][0], pb = g_shellPanels[p][1];
        for (int i = 0; i < layers; ++i) {
            const float grow = Px(1.5f) * static_cast<float>(layers - i);
            dl->AddRectFilled(ImVec2(pa.x - grow, pa.y - grow * 0.5f), ImVec2(pb.x + grow, pb.y + grow), Col(Alpha(kShadowDark, 0.045f)), r + grow);
        }
    }
}

void ShellOutline(ImDrawList* dl, ImVec2 a, ImVec2 b)
{
    FadeOutline(dl, a, b, RadiusShell(), Col(Alpha(kWhite, 0.15f)), Col(Alpha(kWhite, 0.05f)));
}
}

float g_topStrip = 0.0f;   // logical px; see SetTopStrip

void SetTopStrip(float logical) { g_topStrip = logical; }
float TopStrip() { return g_topStrip; }

Shell ShellFor(ImVec2 pos, ImVec2 size, bool sidebar)
{
    Shell s;
    s.margin = Px(12);
    s.gap = Px(12);
    s.radius = RadiusShell();
    s.brandH = Px(60);
    s.markSize = Px(28);
    const float top = g_topStrip > 0.0f ? Px(g_topStrip) : s.margin;
    const ImVec2 a(pos.x + s.margin, pos.y + top), b(pos.x + size.x - s.margin, pos.y + size.y - s.margin);
    s.wide = sidebar && size.x >= Px(1000);
    const float sideW = !sidebar ? 0.0f : s.wide ? Px(220) : Px(60);
    s.sideA = a;
    s.sideB = ImVec2(a.x + sideW, b.y);
    s.mainA = ImVec2(sidebar ? s.sideB.x + s.gap : a.x, a.y);
    s.mainB = b;
    const float rowY = a.y + std::round((s.brandH - s.markSize) * 0.5f);
    if (!sidebar || s.wide) {
        s.markPos = ImVec2(a.x + Px(18), rowY);
    } else {
        s.markPos = ImVec2(std::round(a.x + (sideW - s.markSize) * 0.5f), rowY);
    }
    s.namePos = ImVec2(s.markPos.x + s.markSize + Px(12), std::floor(a.y + (s.brandH - FontPx(theme::F().brand)) * 0.5f));
    return s;
}

ImVec4 ShellFill() { return Alpha(theme::BgLift(), 0.97f); }

void ShellBackdrop(ImDrawList* dl, ImVec2 a, ImVec2 b, const Shell& sh)
{
    g_shellBackA = a;
    g_shellBackB = b;
    g_shellPanelCount = 0;
    if (sh.sideB.x - sh.sideA.x > 1.0f) {
        g_shellPanels[g_shellPanelCount][0] = sh.sideA;
        g_shellPanels[g_shellPanelCount++][1] = sh.sideB;
    }
    g_shellPanels[g_shellPanelCount][0] = sh.mainA;
    g_shellPanels[g_shellPanelCount++][1] = sh.mainB;
    PaintShellBackdrop(dl, a, b);
}

void ShellPanel(ImDrawList* dl, ImVec2 a, ImVec2 b)
{
    dl->AddRectFilled(a, b, Col(ShellFill()), RadiusShell());
    ShellOutline(dl, a, b);
}

void ShellCorners(const char* id, ImVec2 a, ImVec2 b)
{
    if (b.x - a.x < Px(40) || b.y - a.y < Px(40)) return;
    ImGuiContext& g = *ImGui::GetCurrentContext();
    ImGuiWindow* parent = g.CurrentWindow;
    const ImGuiLastItemData keptItem = g.LastItemData;
    const ImVec2 keptPos = parent->DC.CursorPos, keptMax = parent->DC.CursorMaxPos, keptPrev = parent->DC.CursorPosPrevLine;
    const ImVec2 keptLine = parent->DC.CurrLineSize, keptPrevLine = parent->DC.PrevLineSize;
    const bool keptSame = parent->DC.IsSameLine;

    ImGui::SetCursorScreenPos(a);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 1.0f);
    if (ImGui::BeginChild(id, ImVec2(b.x - a.x, b.y - a.y), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                              ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float r = RadiusShell();
        const float quarter = 1.5707963f;
        struct Corner {
            ImVec2 lo, hi;     // the square that holds the corner
            ImVec2 c;          // the centre of its arc
            float from;        // the angle the arc starts at
        };
        const Corner corners[4] = {
            {a, ImVec2(a.x + r, a.y + r), ImVec2(a.x + r, a.y + r), quarter * 2.0f},
            {ImVec2(b.x - r, a.y), ImVec2(b.x, a.y + r), ImVec2(b.x - r, a.y + r), quarter * 3.0f},
            {ImVec2(b.x - r, b.y - r), b, ImVec2(b.x - r, b.y - r), 0.0f},
            {ImVec2(a.x, b.y - r), ImVec2(a.x + r, b.y), ImVec2(a.x + r, b.y - r), quarter},
        };
        for (const Corner& k : corners) {
            dl->PushClipRect(k.lo, k.hi, true);
            // The backdrop as it is outside the panel, then the panel's own corner over it.
            PaintShellBackdrop(dl, g_shellBackA, g_shellBackB);
            dl->PathLineTo(k.c);
            dl->PathArcTo(k.c, r, k.from, k.from + quarter, 16);
            dl->PathFillConvex(Col(ShellFill()));
            dl->PopClipRect();
        }
        // The hairline, over whatever ran under the edge.
        ShellOutline(dl, a, b);
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);

    parent->DC.CursorPos = keptPos;
    parent->DC.CursorMaxPos = keptMax;
    parent->DC.CursorPosPrevLine = keptPrev;
    parent->DC.CurrLineSize = keptLine;
    parent->DC.PrevLineSize = keptPrevLine;
    parent->DC.IsSameLine = keptSame;
    g.LastItemData = keptItem;
}

void GridSparks(ImDrawList* dl, ImVec2 a, ImVec2 b, float cell, ImVec2 glow)
{
    if (cell < 4.0f || b.x <= a.x || b.y <= a.y) return;
    const double t = g_motion;
    const float W = b.x - a.x, H = b.y - a.y;
    const float len = cell * 3.0f;
    const ImVec4 sky = theme::Sky();
    // As bright as the grid is there: the lines fade with distance from the glow point.
    const float reach = std::max(W, H) * 0.75f;
    auto fade = [&](float x, float y) { const float q = std::clamp(1.0f - std::hypot(x - glow.x, y - glow.y) / reach, 0.0f, 1.0f); return q * q; };
    auto hash = [](uint32_t x) {
        x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16;
        return x;
    };
    dl->PushClipRect(a, b, true);
    for (uint32_t i = 0; i < 6; ++i) {
        // Each spark runs one lane per cycle, then picks another lane.
        const double period = 9.0 + 2.3 * i;
        const double u = t / period + 0.37 * i;
        const uint32_t cycle = static_cast<uint32_t>(u);
        const float f = static_cast<float>(u - std::floor(u));
        const uint32_t h = hash(i * 131u + cycle * 977u + 7u);
        const bool horizontal = (i % 2u) == 0u;
        const bool forward = (h & 1u) != 0u;
        const float span = (horizontal ? W : H) + len * 2.0f;
        const float lanes = std::max(1.0f, std::floor((horizontal ? H : W) / cell));
        const float lane = static_cast<float>((h >> 8) % static_cast<uint32_t>(lanes));
        const float along = (forward ? f : 1.0f - f) * span - len;
        float k = std::sin(f * 3.1415927f);   // fades in and out over the run
        ImU32 head = 0;
        const ImU32 tail = Col(Alpha(sky, 0.0f));
        if (horizontal) {
            const float y = std::round(a.y + std::fmod(glow.y - a.y, cell) + lane * cell);
            const float x = a.x + along;
            k *= fade(x, y);
            head = Col(Alpha(sky, 0.5f * k));
            const float x0 = forward ? x - len : x + len;
            if (forward) dl->AddRectFilledMultiColor(ImVec2(x0, y), ImVec2(x, y + 1.0f), tail, head, head, tail);
            else dl->AddRectFilledMultiColor(ImVec2(x, y), ImVec2(x0, y + 1.0f), head, tail, tail, head);
            dl->AddRectFilled(ImVec2(x - 1.0f, y - 1.0f), ImVec2(x + 2.0f, y + 2.0f), Col(Alpha(sky, 0.85f * k)), 1.0f);
        } else {
            const float x = std::round(a.x + std::fmod(glow.x - a.x, cell) + lane * cell);
            const float y = a.y + along;
            k *= fade(x, y);
            head = Col(Alpha(sky, 0.5f * k));
            const float y0 = forward ? y - len : y + len;
            if (forward) dl->AddRectFilledMultiColor(ImVec2(x, y0), ImVec2(x + 1.0f, y), tail, tail, head, head);
            else dl->AddRectFilledMultiColor(ImVec2(x, y), ImVec2(x + 1.0f, y0), head, head, tail, tail);
            dl->AddRectFilled(ImVec2(x - 1.0f, y - 1.0f), ImVec2(x + 2.0f, y + 2.0f), Col(Alpha(sky, 0.85f * k)), 1.0f);
        }
    }
    dl->PopClipRect();
}

void PageGrid(ImDrawList* dl, ImVec2 a, ImVec2 b, float cell, ImVec2 glow)
{
    if (cell < 4.0f) return;
    const float reach = std::max(b.x - a.x, b.y - a.y) * 0.75f;
    const ImVec4 sky = theme::Sky();
    auto fade = [&](float d) { const float t = std::clamp(1.0f - d / reach, 0.0f, 1.0f); return t * t; };
    // Lines in segments of one cell, so each piece can take its own strength.
    const float x0 = a.x + std::fmod(glow.x - a.x, cell) - cell, y0 = a.y + std::fmod(glow.y - a.y, cell) - cell;
    for (float x = x0; x <= b.x; x += cell) {
        if (x < a.x) continue;
        for (float y = y0; y < b.y; y += cell) {
            const float ya = std::max(y, a.y), yb = std::min(y + cell, b.y);
            if (yb <= ya) continue;
            const float k = fade(std::hypot(x - glow.x, (ya + yb) * 0.5f - glow.y));
            if (k <= 0.01f) continue;
            dl->AddLine(ImVec2(std::round(x) + 0.5f, ya), ImVec2(std::round(x) + 0.5f, yb), Col(Alpha(sky, 0.03f * k)));
        }
    }
    for (float y = y0; y <= b.y; y += cell) {
        if (y < a.y) continue;
        for (float x = x0; x < b.x; x += cell) {
            const float xa = std::max(x, a.x), xb = std::min(x + cell, b.x);
            if (xb <= xa) continue;
            const float k = fade(std::hypot((xa + xb) * 0.5f - glow.x, y - glow.y));
            if (k <= 0.01f) continue;
            dl->AddLine(ImVec2(xa, std::round(y) + 0.5f), ImVec2(xb, std::round(y) + 0.5f), Col(Alpha(sky, 0.03f * k)));
            const float kd = fade(std::hypot(x - glow.x, y - glow.y) * 1.6f);
            if (kd > 0.05f && x >= a.x) dl->AddRectFilled(ImVec2(std::round(x) - 0.5f, std::round(y) - 0.5f), ImVec2(std::round(x) + 1.5f, std::round(y) + 1.5f),
                                                          Col(Alpha(sky, 0.12f * kd)));
        }
    }
}

void FadeLine(ImDrawList* dl, float x0, float x1, float y, ImU32 col)
{
    if (x1 - x0 < 2.0f || (col & IM_COL32_A_MASK) == 0) return;
    const float top = std::floor(y), f = std::min(Px(56), (x1 - x0) * 0.25f);
    const ImU32 none = col & ~IM_COL32_A_MASK;
    dl->AddRectFilledMultiColor(ImVec2(x0, top), ImVec2(x0 + f, top + 1.0f), none, col, col, none);
    dl->AddRectFilled(ImVec2(x0 + f, top), ImVec2(x1 - f, top + 1.0f), col);
    dl->AddRectFilledMultiColor(ImVec2(x1 - f, top), ImVec2(x1, top + 1.0f), col, none, none, col);
}

void FadeLineV(ImDrawList* dl, float x, float y0, float y1, ImU32 col)
{
    if (y1 - y0 < 2.0f || (col & IM_COL32_A_MASK) == 0) return;
    const float left = std::floor(x), f = std::min(Px(56), (y1 - y0) * 0.25f);
    const ImU32 none = col & ~IM_COL32_A_MASK;
    dl->AddRectFilledMultiColor(ImVec2(left, y0), ImVec2(left + 1.0f, y0 + f), none, none, col, col);
    dl->AddRectFilled(ImVec2(left, y0 + f), ImVec2(left + 1.0f, y1 - f), col);
    dl->AddRectFilledMultiColor(ImVec2(left, y1 - f), ImVec2(left + 1.0f, y1), col, col, none, none);
}

void FadeOutline(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius, ImU32 top, ImU32 bottom)
{
    const int v0 = dl->VtxBuffer.Size;
    dl->AddRect(a, b, IM_COL32_WHITE, radius);
    const ImVec4 f0 = ImGui::ColorConvertU32ToFloat4(top), f1 = ImGui::ColorConvertU32ToFloat4(bottom);
    const float span = std::max(1.0f, b.y - a.y);
    for (int i = v0; i < dl->VtxBuffer.Size; ++i) {
        ImDrawVert& v = dl->VtxBuffer[i];
        const float t = std::clamp((v.pos.y - a.y) / span, 0.0f, 1.0f);
        const float edge = static_cast<float>((v.col >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f;   // AA fringe
        const ImVec4 c(f0.x + (f1.x - f0.x) * t, f0.y + (f1.y - f0.y) * t, f0.z + (f1.z - f0.z) * t, (f0.w + (f1.w - f0.w) * t) * edge);
        v.col = ImGui::ColorConvertFloat4ToU32(c);
    }
}

void GradientRect(ImDrawList* dl, ImVec2 a, ImVec2 b, float rounding, ImU32 c0, ImU32 c1, bool vertical, ImDrawFlags flags)
{
    const int v0 = dl->VtxBuffer.Size;
    dl->AddRectFilled(a, b, IM_COL32_WHITE, rounding, flags);
    const ImVec4 f0 = ImGui::ColorConvertU32ToFloat4(c0), f1 = ImGui::ColorConvertU32ToFloat4(c1);
    const float span = vertical ? std::max(1.0f, b.y - a.y) : std::max(1.0f, b.x - a.x);
    for (int i = v0; i < dl->VtxBuffer.Size; ++i) {
        ImDrawVert& v = dl->VtxBuffer[i];
        const float t = std::clamp(vertical ? (v.pos.y - a.y) / span : (v.pos.x - a.x) / span, 0.0f, 1.0f);
        const float edge = static_cast<float>((v.col >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f;   // AA fringe
        const ImVec4 c(f0.x + (f1.x - f0.x) * t, f0.y + (f1.y - f0.y) * t, f0.z + (f1.z - f0.z) * t, (f0.w + (f1.w - f0.w) * t) * edge);
        v.col = ImGui::ColorConvertFloat4ToU32(c);
    }
}

void DashedRect(ImDrawList* dl, ImVec2 a, ImVec2 b, float rounding, ImU32 col, float dash, float gap, float thickness)
{
    if ((col & IM_COL32_A_MASK) == 0 || dash <= 0.0f || gap <= 0.0f) return;
    // The outline as a closed polyline, then walked: 'left' is what remains of the current dash or gap.
    dl->PathRect(ImVec2(a.x + 0.5f, a.y + 0.5f), ImVec2(b.x - 0.5f, b.y - 0.5f), rounding);
    ImVector<ImVec2> pts = dl->_Path;
    dl->PathClear();
    if (pts.Size < 2) return;
    pts.push_back(pts[0]);
    bool on = true;
    float left = dash;
    for (int i = 0; i + 1 < pts.Size; ++i) {
        const ImVec2 p = pts[i], q = pts[i + 1];
        const float len = std::sqrt((q.x - p.x) * (q.x - p.x) + (q.y - p.y) * (q.y - p.y));
        if (len <= 0.0f) continue;
        const ImVec2 d((q.x - p.x) / len, (q.y - p.y) / len);
        float t = 0.0f;
        while (t < len) {
            const float step = std::min(left, len - t);
            if (on) {
                if (dl->_Path.Size == 0) dl->PathLineTo(ImVec2(p.x + d.x * t, p.y + d.y * t));
                dl->PathLineTo(ImVec2(p.x + d.x * (t + step), p.y + d.y * (t + step)));
            }
            t += step;
            left -= step;
            if (left <= 0.001f) {
                if (on) dl->PathStroke(col, 0, thickness);
                on = !on;
                left = on ? dash : gap;
            }
        }
    }
    if (dl->_Path.Size > 1) dl->PathStroke(col, 0, thickness);
    else dl->PathClear();
}

void RadialGlow(ImDrawList* dl, ImVec2 c, float radius, ImU32 inner, ImU32 outer, int segments)
{
    if (radius <= 0.0f || segments < 8) return;
    const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
    // Two rings of vertices (centre, middle at 45 %, edge) so the falloff is soft, not linear.
    ImVec4 ci = ImGui::ColorConvertU32ToFloat4(inner), co = ImGui::ColorConvertU32ToFloat4(outer);
    const ImU32 mid = ImGui::ColorConvertFloat4ToU32(ImVec4(ci.x + (co.x - ci.x) * 0.7f, ci.y + (co.y - ci.y) * 0.7f, ci.z + (co.z - ci.z) * 0.7f,
                                                            ci.w + (co.w - ci.w) * 0.7f));
    const int vtx = 1 + segments * 2, idx = segments * 3 + segments * 6;
    dl->PrimReserve(idx, vtx);
    const ImDrawIdx base = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
    dl->PrimWriteVtx(c, uv, inner);
    for (int i = 0; i < segments; ++i) {
        const float a = static_cast<float>(i) / static_cast<float>(segments) * 6.2831853f;
        const float cs = std::cos(a), sn = std::sin(a);
        dl->PrimWriteVtx(ImVec2(c.x + cs * radius * 0.45f, c.y + sn * radius * 0.45f), uv, mid);
        dl->PrimWriteVtx(ImVec2(c.x + cs * radius, c.y + sn * radius), uv, outer);
    }
    for (int i = 0; i < segments; ++i) {
        const int j = (i + 1) % segments;
        const ImDrawIdx m0 = static_cast<ImDrawIdx>(base + 1 + i * 2), e0 = static_cast<ImDrawIdx>(m0 + 1);
        const ImDrawIdx m1 = static_cast<ImDrawIdx>(base + 1 + j * 2), e1 = static_cast<ImDrawIdx>(m1 + 1);
        dl->PrimWriteIdx(base);
        dl->PrimWriteIdx(m0);
        dl->PrimWriteIdx(m1);
        dl->PrimWriteIdx(m0);
        dl->PrimWriteIdx(e0);
        dl->PrimWriteIdx(e1);
        dl->PrimWriteIdx(m0);
        dl->PrimWriteIdx(e1);
        dl->PrimWriteIdx(m1);
    }
}

void GridField(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius, float cell)
{
    InsetField(dl, a, b, radius);
    dl->PushClipRect(ImVec2(a.x + 1, a.y + 1), ImVec2(b.x - 1, b.y - 1), true);
    const ImU32 line = Col(Alpha(theme::Sky(), 0.10f));
    for (float x = a.x + cell; x < b.x; x += cell) dl->AddLine(ImVec2(std::round(x) + 0.5f, a.y), ImVec2(std::round(x) + 0.5f, b.y), line);
    for (float y = a.y + cell; y < b.y; y += cell) dl->AddLine(ImVec2(a.x, std::round(y) + 0.5f), ImVec2(b.x, std::round(y) + 0.5f), line);
    dl->PopClipRect();
    dl->AddRect(a, b, Col(Alpha(theme::Accent(), 0.25f)), radius);
}

// ------------------------------------------------------------------ structure
// The cards being drawn (their ids), so EndCard can note each one's size for its shadow.
static ImVector<ImGuiID> g_cardStack;

bool BeginCard(const char* id, ImVec2 size)
{
    ImGuiChildFlags flags = ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding;
    if (size.y == 0.0f) flags |= ImGuiChildFlags_AutoResizeY;
    // The shadow goes in before the card: ImGui draws a child's fill into its parent's list, so
    // anything added after EndChild would land on top of the fill. A card's size is only known
    // once it has been laid out, so the shadow uses the size from the frame before.
    const ImGuiID key = ImGui::GetID(id);
    g_cardStack.push_back(key);
    {
        ImGuiStorage* st = ImGui::GetStateStorage();
        const float lw = st->GetFloat(key, 0.0f), lh = st->GetFloat(key + 1, 0.0f);
        if (lw > 0.0f && lh > 0.0f) {
            const ImVec2 p = ImGui::GetCursorScreenPos();
            RaisedShadow(ImGui::GetWindowDrawList(), p, ImVec2(p.x + lw, p.y + lh), RadiusCard(), 0.8f);
        }
    }
    ImGui::PushStyleColor(ImGuiCol_ChildBg, Alpha(theme::Surface(), 0.96f));
    ImGui::PushStyleColor(ImGuiCol_Border, Alpha(kWhite, 0.08f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Pad(), Pad()));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, RadiusCard());
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
    const bool open = ImGui::BeginChild(id, size, flags, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);
    if (open) {
        // Matte: one flat fill and a crisp hairline. Depth is the shadow under the card.
    }
    return open;
}

void EndCard()
{
    ImGui::EndChild();
    if (!g_cardStack.empty()) {
        const ImGuiID key = g_cardStack.back();
        g_cardStack.pop_back();
        const ImVec2 sz = ImGui::GetItemRectSize();
        ImGuiStorage* st = ImGui::GetStateStorage();
        st->SetFloat(key, sz.x);
        st->SetFloat(key + 1, sz.y);
    }
}

void PopupShadow()
{
    const ImVec2 p = ImGui::GetWindowPos(), s = ImGui::GetWindowSize();
    // A popup that sizes itself has no size on its first frame.
    if (s.x < Px(24) || s.y < Px(24)) return;
    FloatShadow(ImGui::GetWindowDrawList(), p, ImVec2(p.x + s.x, p.y + s.y), ImGui::GetCurrentWindow()->WindowRounding);
}

void EndScrollChild()
{
    // Ends a scrolling page and lays a fade over the edge its content runs under: the top once
    // it has scrolled, the bottom while there is more below. The fade lives in a sibling child
    // that takes no input, so it is drawn over the page's cards and never under the pointer.
    ImGuiWindow* page = ImGui::GetCurrentWindow();
    const ImVec2 pos = page->Pos;
    const ImVec2 size(page->Size.x - (page->ScrollbarY ? page->ScrollbarSizes.x : 0.0f), page->Size.y);
    const float fadeH = Px(44);
    const float top = std::clamp(page->Scroll.y / fadeH, 0.0f, 1.0f);
    const float bottom = std::clamp((page->ScrollMax.y - page->Scroll.y) / fadeH, 0.0f, 1.0f);
    const ImGuiID pageId = page->ID;
    ImGui::EndChild();
    if ((top <= 0.0f && bottom <= 0.0f) || size.x <= 1.0f || size.y <= fadeH * 2.0f) return;

    ImGuiContext& g = *ImGui::GetCurrentContext();
    ImGuiWindow* parent = g.CurrentWindow;
    const ImGuiLastItemData keptItem = g.LastItemData;
    const ImVec2 keptPos = parent->DC.CursorPos, keptMax = parent->DC.CursorMaxPos, keptPrev = parent->DC.CursorPosPrevLine;
    const ImVec2 keptLine = parent->DC.CurrLineSize, keptPrevLine = parent->DC.PrevLineSize;
    const bool keptSame = parent->DC.IsSameLine;

    ImGui::PushID(static_cast<int>(pageId));
    ImGui::SetCursorScreenPos(pos);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    if (ImGui::BeginChild("##scrollfade", size, ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                              ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImU32 none = Col(Alpha(theme::BgLift(), 0.0f));
        if (top > 0.0f)
            GradientRect(dl, pos, ImVec2(pos.x + size.x, pos.y + fadeH), 0.0f, Col(Alpha(theme::BgLift(), 0.90f * top)), none, true);
        if (bottom > 0.0f)
            GradientRect(dl, ImVec2(pos.x, pos.y + size.y - fadeH), ImVec2(pos.x + size.x, pos.y + size.y), 0.0f, none, Col(Alpha(theme::BgLift(), 0.90f * bottom)), true);
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopID();

    parent->DC.CursorPos = keptPos;
    parent->DC.CursorMaxPos = keptMax;
    parent->DC.CursorPosPrevLine = keptPrev;
    parent->DC.CurrLineSize = keptLine;
    parent->DC.PrevLineSize = keptPrevLine;
    parent->DC.IsSameLine = keptSame;
    g.LastItemData = keptItem;
}

void InfoRow(const char* key, const char* value, const char* tip, bool line)
{
    ImFont* sf = FontOr(theme::F().smallText);
    const float spx = FontPx(sf);
    const float iw = ImGui::GetContentRegionAvail().x;
    const float rowH = Px(32);
    const ImVec2 o = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (line) FadeLine(dl, o.x, o.x + iw, o.y + 0.5f, Col(theme::RowLine()));
    const float ty = std::floor(o.y + (rowH - spx) * 0.5f);
    dl->AddText(sf, spx, ImVec2(o.x, ty), Col(theme::TextMuted()), key);
    const float kw = TextW(sf, key) + Px(16);
    bool clipped = false;
    const std::string t = EndEllipsis(sf, value, iw - kw, &clipped);
    dl->AddText(sf, spx, ImVec2(std::round(o.x + iw - TextW(sf, t.c_str())), ty), Col(theme::Text()), t.c_str());
    ImGui::Dummy(ImVec2(iw, rowH));
    const bool hasTip = tip && tip[0];
    if ((clipped || hasTip) && ImGui::IsItemHovered()) Tooltip(hasTip ? tip : value);
}

std::string ShortDate(const std::string& iso)
{
    static const char* const months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    if (iso.size() != 10 || iso[4] != '-' || iso[7] != '-') return iso;
    for (size_t i : {0u, 1u, 2u, 3u, 5u, 6u, 8u, 9u})
        if (iso[i] < '0' || iso[i] > '9') return iso;
    const int month = (iso[5] - '0') * 10 + (iso[6] - '0');
    const int day = (iso[8] - '0') * 10 + (iso[9] - '0');
    if (month < 1 || month > 12 || day < 1 || day > 31) return iso;
    return std::to_string(day) + " " + months[month - 1] + " " + iso.substr(0, 4);
}

void CardHeader(const char* title, const char* hint)
{
    // One 20 px text line, then 12 px to the first row (rows bring their own 8 px padding).
    TitleItem(title, hint, Px(20));
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    win->DC.CursorPos.y = std::floor(win->DC.CursorPosPrevLine.y + win->DC.PrevLineSize.y + Px(tok::kSpace3));
}

void StatusDot(ImDrawList* dl, ImVec2 center, ImVec4 color, float radius)
{
    dl->AddCircleFilled(ImVec2(std::round(center.x), std::round(center.y)), S(radius), Col(color), 16);
}

float BadgeW(const char* text) { return std::round(TextW(theme::F().smallText, text) + Px(8) * 2.0f); }

float BadgeAt(ImDrawList* dl, ImVec2 pos, const char* text, ImVec4 color)
{
    ImFont* f = FontOr(theme::F().smallText);
    const float px = FontPx(f);
    const float h = Px(20), padX = Px(8);
    const float wdt = BadgeW(text);
    dl->AddRectFilled(pos, ImVec2(pos.x + wdt, pos.y + h), Col(Alpha(color, 0.12f)), RadiusSm());
    dl->AddRect(pos, ImVec2(pos.x + wdt, pos.y + h), Col(Alpha(color, 0.40f)), RadiusSm());
    dl->AddText(f, px, ImVec2(pos.x + padX, std::floor(pos.y + (h - px) * 0.5f)), Col(Mix(color, kWhite, 0.10f)), text);
    return wdt;
}

void BrandMarkAt(ImDrawList* dl, ImVec2 p, float size, float alpha, float drawn)
{
    // Two interlocked diamonds: the left one passes over the right one at the top crossing and
    // under it at the bottom one. The numbers are the ones in tools/brand/logo.py (a box 32 units
    // wide, the mark centred at 16,16); here 26 units fill the given size.
    const float u = size / 26.0f;
    const ImVec2 c(p.x + size * 0.5f, p.y + size * 0.5f);
    const float R = 9.0f * u, d = 5.2f * u, sw = std::max(1.5f, 2.6f * u), g = sw * 0.5f + std::max(0.75f, u);
    const float k = 0.70710678f * g;
    const ImVec2 lc(c.x - d, c.y), rc(c.x + d, c.y);
    const ImVec2 x1(c.x, c.y - (R - d)), x2(c.x, c.y + (R - d));
    const ImVec4 light(0x4D / 255.0f, 0xB0 / 255.0f, 0xFF / 255.0f, 1.0f), deep(0x1A / 255.0f, 0x8B / 255.0f, 0xDD / 255.0f, 1.0f);
    // Each diamond is one open line that starts and ends either side of the gap where the other
    // one passes over it.
    const ImVec2 right[6] = {ImVec2(x1.x + k, x1.y - k), ImVec2(rc.x, rc.y - R), ImVec2(rc.x + R, rc.y), ImVec2(rc.x, rc.y + R), ImVec2(rc.x - R, rc.y), ImVec2(x1.x - k, x1.y + k)};
    const ImVec2 left[6] = {ImVec2(x2.x - k, x2.y + k), ImVec2(lc.x, lc.y + R), ImVec2(lc.x - R, lc.y), ImVec2(lc.x, lc.y - R), ImVec2(lc.x + R, lc.y), ImVec2(x2.x + k, x2.y - k)};
    // 'drawn' below 1 shows the lines part of the way along (the startup animation draws them).
    const auto strand = [&](const ImVec2* pts, ImVec4 colour, float progress) {
        if (progress <= 0.0f) return;
        float seg[5], total = 0.0f;
        for (int i = 0; i < 5; ++i) {
            seg[i] = std::sqrt((pts[i + 1].x - pts[i].x) * (pts[i + 1].x - pts[i].x) + (pts[i + 1].y - pts[i].y) * (pts[i + 1].y - pts[i].y));
            total += seg[i];
        }
        ImVec2 out[6];
        int n = 0;
        out[n++] = pts[0];
        float left = total * std::min(1.0f, progress);
        for (int i = 0; i < 5 && left > 0.0f; ++i) {
            if (progress >= 1.0f || seg[i] <= left) {
                out[n++] = pts[i + 1];
                left -= seg[i];
            } else {
                out[n++] = ImLerp(pts[i], pts[i + 1], left / std::max(0.001f, seg[i]));
                left = 0.0f;
            }
        }
        const ImU32 col = Col(Alpha(colour, alpha));
        dl->AddPolyline(out, n, col, ImDrawFlags_None, sw);
        // Round joins and ends (skipped while fading, where the overlaps would show).
        if (alpha >= 0.99f)
            for (int i = 0; i < n; ++i) dl->AddCircleFilled(out[i], sw * 0.5f, col, 12);
    };
    // The left diamond starts first; the right one follows a beat later.
    strand(right, deep, drawn >= 1.0f ? 1.0f : std::clamp(drawn * 1.3f - 0.3f, 0.0f, 1.0f));
    strand(left, light, drawn >= 1.0f ? 1.0f : std::clamp(drawn * 1.3f, 0.0f, 1.0f));
}

float KeycapW(const char* text)
{
    return std::max(Px(28), std::round(TextW(theme::F().monoSmall, text) + Px(16)));
}

float KeycapAt(ImDrawList* dl, ImVec2 pos, const char* text)
{
    const float kw = KeycapW(text), kh = Px(24);
    const float r = RadiusSm();
    // The key's side (2 px below) and its top.
    dl->AddRectFilled(ImVec2(pos.x, pos.y + Px(2)), ImVec2(pos.x + kw, pos.y + kh), Col(theme::Bg()), r);
    dl->AddRectFilled(pos, ImVec2(pos.x + kw, pos.y + kh - Px(2)), Col(theme::Surface2()), r);
    dl->AddRect(pos, ImVec2(pos.x + kw, pos.y + kh - Px(2)), Col(Alpha(ImVec4(1, 1, 1, 1), 0.10f)), r);
    ImFont* f = theme::F().monoSmall;
    const float px = FontPx(f);
    dl->AddText(f, px, ImVec2(std::round(pos.x + (kw - TextW(f, text)) * 0.5f), std::round(pos.y + (kh - Px(2) - px) * 0.5f)), Col(theme::Text()), text);
    return kw;
}

void EmptyState(const char* title, const char* body)
{
    const float availW = ImGui::GetContentRegionAvail().x;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float mark = Px(48);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    BrandMarkAt(dl, ImVec2(std::round(p.x + (availW - mark) * 0.5f), p.y), mark);
    ImGui::Dummy(ImVec2(availW, mark + Px(16)));
    ImFont* hf = FontOr(theme::F().heading);
    const float tw = TextW(hf, title);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (availW - tw) * 0.5f));
    ImGui::PushFont(hf);
    ImGui::TextUnformatted(title);
    ImGui::PopFont();
    if (body && *body) {
        ImGui::Dummy(ImVec2(0, Px(2)));
        // Centred, wrapped body text.
        ImFont* bf = FontOr(theme::F().body);
        const float maxW = std::min(availW, Px(440));
        const float x0 = ImGui::GetCursorPosX();
        const char* s = body;
        const char* end = body + std::strlen(body);
        const float scale = FontPx(bf) / bf->FontSize;
        ImGui::PushStyleColor(ImGuiCol_Text, theme::TextMuted());
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(Px(8), Px(4)));
        while (s < end) {
            const char* lineEnd = bf->CalcWordWrapPositionA(scale, s, end, maxW);
            if (lineEnd <= s) lineEnd = s + 1;
            const char* trimmed = lineEnd;
            while (trimmed > s && trimmed[-1] == ' ') --trimmed;
            const float lw = TextW(bf, s, trimmed);
            ImGui::SetCursorPosX(x0 + std::max(0.0f, (availW - lw) * 0.5f));
            ImGui::TextUnformatted(s, trimmed);
            s = lineEnd;
            while (s < end && *s == ' ') ++s;
        }
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    }
}

// ------------------------------------------------------------------ icons
void DrawIcon(ImDrawList* dl, Icon icon, ImVec2 c, ImU32 color, float size)
{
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
    case Icon::Close:
        line(-0.25f, -0.25f, 0.25f, 0.25f);
        line(-0.25f, 0.25f, 0.25f, -0.25f);
        break;
    case Icon::Check: poly3(-0.28f, 0.0f, -0.08f, 0.2f, 0.3f, -0.2f); break;
    case Icon::Plus:
        line(-0.28f, 0.0f, 0.28f, 0.0f);
        line(0.0f, -0.28f, 0.0f, 0.28f);
        break;
    case Icon::Info:
        dl->AddCircleFilled(ImVec2(c.x, c.y - 0.2f * s), th * 0.8f, color);
        line(0.0f, -0.04f, 0.0f, 0.26f);
        break;
    case Icon::Alert:
        line(0.0f, -0.26f, 0.0f, 0.06f);
        dl->AddCircleFilled(ImVec2(c.x, c.y + 0.22f * s), th * 0.8f, color);
        break;
    case Icon::Folder: {
        const ImVec2 a(c.x - 0.36f * s, c.y - 0.26f * s), b(c.x + 0.36f * s, c.y + 0.28f * s);
        const ImVec2 pts[6] = {ImVec2(a.x, b.y), ImVec2(a.x, a.y), ImVec2(c.x - 0.06f * s, a.y), ImVec2(c.x + 0.04f * s, a.y + 0.12f * s),
                               ImVec2(b.x, a.y + 0.12f * s), ImVec2(b.x, b.y)};
        dl->AddPolyline(pts, 6, color, ImDrawFlags_Closed, th);
        break;
    }
    case Icon::ChevronLeft: poly3(0.12f, -0.25f, -0.13f, 0.0f, 0.12f, 0.25f); break;
    case Icon::ChevronRight: poly3(-0.12f, -0.25f, 0.13f, 0.0f, -0.12f, 0.25f); break;
    case Icon::Grid: {
        const float g = 0.06f, e = 0.36f;
        const float r = std::max(1.0f, s * 0.06f);
        for (int i = 0; i < 4; ++i) {
            const float x = (i % 2) ? g : -e, y = (i / 2) ? g : -e;
            dl->AddRect(ImVec2(c.x + x * s, c.y + y * s), ImVec2(c.x + (x + e - g) * s, c.y + (y + e - g) * s), color, r, 0, th);
        }
        break;
    }
    case Icon::Download:
        line(0.0f, -0.34f, 0.0f, 0.12f);
        poly3(-0.2f, -0.06f, 0.0f, 0.14f, 0.2f, -0.06f);
        line(-0.32f, 0.34f, 0.32f, 0.34f);
        break;
    case Icon::Gear: {
        dl->AddCircle(c, 0.14f * s, color, 16, th);
        for (int i = 0; i < 8; ++i) {
            const float ang = static_cast<float>(i) * 3.14159265f / 4.0f;
            const float ca = std::cos(ang), sa = std::sin(ang);
            line(ca * 0.26f, sa * 0.26f, ca * 0.38f, sa * 0.38f);
        }
        dl->AddCircle(c, 0.27f * s, color, 20, th);
        break;
    }
    case Icon::Search:
        dl->AddCircle(ImVec2(c.x - 0.06f * s, c.y - 0.06f * s), 0.24f * s, color, 20, th);
        line(0.12f, 0.12f, 0.34f, 0.34f);
        break;
    case Icon::Play: {
        const ImVec2 p1(c.x - 0.2f * s, c.y - 0.28f * s), p2(c.x + 0.3f * s, c.y), p3(c.x - 0.2f * s, c.y + 0.28f * s);
        dl->AddTriangleFilled(p1, p2, p3, color);
        break;
    }
    case Icon::Help: {
        // A question mark in a circle.
        dl->AddCircle(c, 0.38f * s, color, 24, th);
        dl->PathArcTo(ImVec2(c.x, c.y - 0.08f * s), 0.12f * s, 3.14159265f * 1.05f, 3.14159265f * 2.35f, 12);
        dl->PathLineTo(ImVec2(c.x, c.y + 0.1f * s));
        dl->PathStroke(color, ImDrawFlags_None, th);
        dl->AddCircleFilled(ImVec2(c.x, c.y + 0.22f * s), th * 0.75f, color);
        break;
    }
    case Icon::Pulse: {
        // A value line with one spike: "running".
        const ImVec2 pts[6] = {ImVec2(c.x - 0.38f * s, c.y), ImVec2(c.x - 0.16f * s, c.y), ImVec2(c.x - 0.06f * s, c.y - 0.28f * s),
                               ImVec2(c.x + 0.08f * s, c.y + 0.28f * s), ImVec2(c.x + 0.18f * s, c.y), ImVec2(c.x + 0.38f * s, c.y)};
        dl->AddPolyline(pts, 6, color, ImDrawFlags_None, th);
        break;
    }
    case Icon::Send:
        line(-0.3f, 0.0f, 0.28f, 0.0f);
        poly3(0.06f, -0.22f, 0.28f, 0.0f, 0.06f, 0.22f);
        break;
    case Icon::Bookmark: {
        const ImVec2 pts[5] = {ImVec2(c.x - 0.22f * s, c.y + 0.32f * s), ImVec2(c.x - 0.22f * s, c.y - 0.32f * s),
                               ImVec2(c.x + 0.22f * s, c.y - 0.32f * s), ImVec2(c.x + 0.22f * s, c.y + 0.32f * s), ImVec2(c.x, c.y + 0.14f * s)};
        dl->AddPolyline(pts, 5, color, ImDrawFlags_Closed, th);
        break;
    }
    case Icon::Star:
    case Icon::StarFilled: {
        // Five points, the first straight up; the filled one is the same outline over its fill.
        ImVec2 pts[10];
        for (int i = 0; i < 10; ++i) {
            const float a = -3.14159265f * 0.5f + 3.14159265f * static_cast<float>(i) / 5.0f;
            const float r = (i % 2 == 0 ? 0.40f : 0.17f) * s;
            pts[i] = ImVec2(c.x + std::cos(a) * r, c.y + 0.03f * s + std::sin(a) * r);
        }
        if (icon == Icon::StarFilled) dl->AddConcavePolyFilled(pts, 10, color);
        dl->AddPolyline(pts, 10, color, ImDrawFlags_Closed, th);
        break;
    }
    case Icon::Pin:
    case Icon::PinFilled: {
        // A push pin, leaning to the right: a head that widens into its collar, and the needle.
        // Few, large shapes, so it still reads at the size of a row's icon.
        static constexpr float kBody[6][2] = {{-0.15f, -0.36f}, {0.15f, -0.36f}, {0.12f, -0.07f}, {0.29f, 0.11f}, {-0.29f, 0.11f}, {-0.12f, -0.07f}};
        const float ca = 0.7660f, sa = 0.6428f;   // 40 degrees
        auto turn = [&](float x, float y) { return ImVec2(c.x + (x * ca - y * sa) * s, c.y + 0.02f * s + (x * sa + y * ca) * s); };
        ImVec2 pts[6];
        for (int i = 0; i < 6; ++i) pts[i] = turn(kBody[i][0], kBody[i][1]);
        if (icon == Icon::PinFilled) dl->AddConcavePolyFilled(pts, 6, color);
        dl->AddPolyline(pts, 6, color, ImDrawFlags_Closed, th);
        dl->AddLine(turn(0.0f, 0.11f), turn(0.0f, 0.44f), color, th);
        break;
    }
    case Icon::Person: {
        dl->AddCircle(ImVec2(c.x, c.y - 0.17f * s), 0.14f * s, color, 20, th);
        ImVec2 pts[9];   // the shoulders: half an oval
        for (int i = 0; i < 9; ++i) {
            const float a = 3.14159265f * static_cast<float>(i) / 8.0f;
            pts[i] = ImVec2(c.x - std::cos(a) * 0.28f * s, c.y + 0.32f * s - std::sin(a) * 0.24f * s);
        }
        dl->AddPolyline(pts, 9, color, ImDrawFlags_None, th);
        break;
    }
    case Icon::Coins:
        // A coin, and the edge of the one under it.
        dl->AddCircle(ImVec2(c.x - 0.06f * s, c.y - 0.06f * s), 0.24f * s, color, 24, th);
        line(-0.06f, -0.16f, -0.06f, 0.04f);
        dl->PathArcTo(ImVec2(c.x + 0.08f * s, c.y + 0.08f * s), 0.24f * s, -0.35f, 2.0f, 16);
        dl->PathStroke(color, ImDrawFlags_None, th);
        break;
    case Icon::Box: {
        dl->AddRect(ImVec2(c.x - 0.3f * s, c.y - 0.1f * s), ImVec2(c.x + 0.3f * s, c.y + 0.3f * s), color, 0.0f, 0, th);
        const ImVec2 lid[4] = {ImVec2(c.x - 0.3f * s, c.y - 0.1f * s), ImVec2(c.x - 0.2f * s, c.y - 0.28f * s), ImVec2(c.x + 0.2f * s, c.y - 0.28f * s),
                               ImVec2(c.x + 0.3f * s, c.y - 0.1f * s)};
        dl->AddPolyline(lid, 4, color, ImDrawFlags_None, th);
        line(-0.08f, 0.04f, 0.08f, 0.04f);
        break;
    }
    case Icon::Truck: {
        dl->AddRect(ImVec2(c.x - 0.36f * s, c.y - 0.2f * s), ImVec2(c.x + 0.06f * s, c.y + 0.14f * s), color, 0.0f, 0, th);
        const ImVec2 cab[4] = {ImVec2(c.x + 0.06f * s, c.y - 0.06f * s), ImVec2(c.x + 0.24f * s, c.y - 0.06f * s), ImVec2(c.x + 0.36f * s, c.y + 0.04f * s),
                               ImVec2(c.x + 0.36f * s, c.y + 0.14f * s)};
        dl->AddPolyline(cab, 4, color, ImDrawFlags_None, th);
        line(0.06f, 0.14f, 0.36f, 0.14f);
        dl->AddCircle(ImVec2(c.x - 0.18f * s, c.y + 0.22f * s), 0.08f * s, color, 12, th);
        dl->AddCircle(ImVec2(c.x + 0.2f * s, c.y + 0.22f * s), 0.08f * s, color, 12, th);
        break;
    }
    case Icon::Globe: {
        dl->AddCircle(c, 0.32f * s, color, 28, th);
        line(-0.32f, 0.0f, 0.32f, 0.0f);
        ImVec2 pts[17];   // a meridian
        for (int i = 0; i < 17; ++i) {
            const float a = 2.0f * 3.14159265f * static_cast<float>(i) / 16.0f;
            pts[i] = ImVec2(c.x + std::cos(a) * 0.14f * s, c.y + std::sin(a) * 0.32f * s);
        }
        dl->AddPolyline(pts, 17, color, ImDrawFlags_None, th);
        break;
    }
    case Icon::Sliders: {
        static constexpr float kKnob[3] = {0.12f, -0.14f, 0.04f};
        for (int i = 0; i < 3; ++i) {
            const float y = (static_cast<float>(i) - 1.0f) * 0.22f;
            line(-0.32f, y, 0.32f, y);
            dl->AddCircleFilled(ImVec2(c.x + kKnob[i] * s, c.y + y * s), 0.075f * s, color, 12);
        }
        break;
    }
    }
}

// ------------------------------------------------------------------ buttons and inputs
// Buttons come in a few widths (72, 96, 120, ... in steps of 24), so buttons next to each other
// and under each other share edges instead of each being as wide as its own label.
static float SnapButtonW(float natural)
{
    const float step = Px(24);
    return std::max(Px(72), std::ceil((natural - 0.5f) / step) * step);
}

float ButtonW(const char* label)
{
    const char* end = ImGui::FindRenderedTextEnd(label);
    return SnapButtonW(TextW(theme::F().bodyBold, label, end) + Px(16) * 2.0f);
}

bool Button(const char* label, ButtonKind kind, ImVec2 size)
{
    if (size.x == 0.0f) size.x = ButtonW(label);
    if (size.y == 0.0f) size.y = ControlH();
    int colors = 0;
    PushButtonColors(kind, colors);
    if (kind != ButtonKind::Ghost) {
        // A short shadow under the button, drawn first so the fill covers all but its lower edge.
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float fr = ImGui::GetStyle().FrameRounding;
        dl->AddRectFilled(ImVec2(p.x, p.y + S(3.0f)), ImVec2(p.x + size.x, p.y + size.y + S(3.0f)), Col(Alpha(kShadowDark, 0.18f)), fr);
        dl->AddRectFilled(ImVec2(p.x, p.y + S(1.0f)), ImVec2(p.x + size.x, p.y + size.y + S(1.0f)), Col(Alpha(kShadowDark, 0.40f)), fr);
    }
    if (kind == ButtonKind::Primary) {
        // The accent fill, flat. It is drawn here, under ImGui's (transparent) one;
        // hover comes from the last frame, which is soon enough for a colour.
        const ImGuiID id = ImGui::GetID(label);
        const ImGuiContext& g = *ImGui::GetCurrentContext();
        const bool active = g.ActiveId == id, hovered = g.HoveredIdPreviousFrame == id;
        const ImVec4 c0 = active ? theme::AccentPressed() : hovered ? theme::AccentHover() : theme::AccentFill();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        GradientRect(ImGui::GetWindowDrawList(), p, ImVec2(p.x + size.x, p.y + size.y), ImGui::GetStyle().FrameRounding, Col(c0), Col(c0));
    }
    const bool bold = kind == ButtonKind::Primary || kind == ButtonKind::Soft;
    if (bold) ImGui::PushFont(theme::F().bodyBold);
    const bool r = ImGui::Button(label, size);
    if (bold) ImGui::PopFont();
    if (colors) ImGui::PopStyleColor(colors);
    return r;
}

float ChipW(const char* label)
{
    return std::round(TextW(FontOr(theme::F().smallText), label, ImGui::FindRenderedTextEnd(label)) + Px(12) * 2.0f);
}

bool Chip(const char* label)
{
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    if (win->SkipItems) return false;
    const ImGuiID id = win->GetID(label);
    const ImVec2 p = win->DC.CursorPos;
    const ImRect bb(p, ImVec2(p.x + ChipW(label), p.y + Px(28)));
    ImGui::ItemSize(bb);
    if (!ImGui::ItemAdd(bb, id)) return false;
    bool hovered = false, held = false;
    const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);
    ImDrawList* dl = win->DrawList;
    dl->AddRectFilled(bb.Min, bb.Max, Col(Alpha(theme::Surface2(), held ? 1.0f : hovered ? 0.95f : 0.55f)), Radius());
    dl->AddRect(bb.Min, bb.Max, Col(Alpha(kWhite, hovered ? 0.18f : 0.10f)), Radius());
    ImFont* f = FontOr(theme::F().smallText);
    const float px = FontPx(f);
    dl->AddText(f, px, ImVec2(bb.Min.x + Px(12), std::floor(bb.Min.y + (Px(28) - px) * 0.5f)), Col(hovered ? theme::Text() : Mix(theme::Text(), theme::TextMuted(), 0.5f)),
                label, ImGui::FindRenderedTextEnd(label));
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImGui::RenderNavCursor(bb, id);
    return pressed;
}

float ButtonIconW(const char* label)
{
    const char* end = ImGui::FindRenderedTextEnd(label);
    return SnapButtonW(Px(14) + Px(tok::kIconBox) + Px(8) + TextW(theme::F().bodyBold, label, end) + Px(16));
}

bool ButtonIcon(const char* id, Icon icon, const char* label, ButtonKind kind, ImVec2 size)
{
    if (size.x == 0.0f) size.x = ButtonIconW(label);
    if (size.y == 0.0f) size.y = ControlH();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool r = Button(id, kind, size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec4 ink = kind == ButtonKind::Primary ? theme::AccentInk() : theme::Text();   // Col() applies the disabled alpha
    ImFont* f = kind == ButtonKind::Primary ? theme::F().bodyBold : theme::F().body;
    const float px = FontPx(f);
    // A chevron is a narrow glyph: it gets a narrow box and a smaller gap, so it sits by its label.
    const bool slim = icon == Icon::ChevronLeft || icon == Icon::ChevronRight;
    const float box = slim ? Px(8) : Px(tok::kIconBox);
    const float gap = slim ? Px(6) : Px(8);
    const float contentW = box + gap + TextW(f, label);
    const float x = std::round(p.x + std::max(Px(14), (size.x - contentW) * 0.5f));
    // The icon is centred on the middle of the lowercase letters, which is 1 px under the middle
    // of the text's line box.
    DrawIcon(dl, icon, ImVec2(x + box * 0.5f, std::round(p.y + size.y * 0.5f) + Px(1)), Col(ink), Px(tok::kIconBox));
    dl->AddText(f, px, ImVec2(x + box + gap, std::floor(p.y + (size.y - px) * 0.5f)), Col(ink), label);
    return r;
}

float ToggleW() { return Px(40); }

bool Toggle(const char* id, bool on)
{
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    if (win->SkipItems) return false;
    const ImGuiID gid = win->GetID(id);
    const float frameH = ControlH();
    const float trackH = Px(22);
    const float trackW = ToggleW();
    const ImVec2 pos = win->DC.CursorPos;
    const ImRect bb(pos, ImVec2(pos.x + trackW, pos.y + frameH));
    ImGui::ItemSize(bb, ImGui::GetStyle().FramePadding.y);
    if (!ImGui::ItemAdd(bb, gid)) return false;
    bool hovered = false, held = false;
    const bool pressed = ImGui::ButtonBehavior(bb, gid, &hovered, &held);

    float* t = win->StateStorage.GetFloatRef(gid, on ? 1.0f : 0.0f);
    const float target = on ? 1.0f : 0.0f;
    const float step = ImGui::GetIO().DeltaTime * 9.0f;
    *t = (*t < target) ? std::min(target, *t + step) : std::max(target, *t - step);
    const float e = *t * *t * (3.0f - 2.0f * *t);

    ImDrawList* dl = win->DrawList;
    const ImVec2 tp(pos.x, pos.y + std::round((frameH - trackH) * 0.5f));
    const ImVec2 tq(tp.x + trackW, tp.y + trackH);
    // Off: an inset groove. On: the accent fills it.
    ImVec4 offTrack = theme::Inset();
    ImVec4 onTrack = hovered ? theme::AccentHover() : theme::AccentFill();
    if (hovered) offTrack = Mix(offTrack, kWhite, 0.04f);
    const float tr = Radius();
    dl->AddRectFilled(tp, tq, Col(Mix(offTrack, onTrack, e)), tr);
    if (e < 1.0f) {
        dl->PushClipRect(tp, tq, true);
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * (1.0f - e));
        InsetEdges(dl, tp, tq, tr);
        ImGui::PopStyleVar();
        dl->PopClipRect();
    }
    const float kr = Px(8);
    const float inset = std::round((trackH - kr * 2.0f) * 0.5f);
    const float kx = tp.x + inset + kr + e * (trackW - 2.0f * (inset + kr));
    const ImVec4 knob = Mix(Mix(theme::TextMuted(), kWhite, 0.25f), theme::AccentInk(), e);
    const ImVec2 kc(kx, tp.y + trackH * 0.5f);
    dl->AddRectFilled(ImVec2(kc.x - kr, kc.y - kr + S(1.0f)), ImVec2(kc.x + kr, kc.y + kr + S(1.0f)), Col(Alpha(kShadowDark, 0.40f)), RadiusSm());
    dl->AddRectFilled(ImVec2(kc.x - kr, kc.y - kr), ImVec2(kc.x + kr, kc.y + kr), Col(knob), RadiusSm());
    ImGui::RenderNavCursor(bb, gid);
    return pressed;
}

bool SliderTrack(const char* id, double* v, double min, double max, double step, float width, bool* released)
{
    if (released) *released = false;
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    if (win->SkipItems) return false;
    const ImGuiID tid = ImGui::GetID(id);
    const float h = ControlH();
    const ImVec2 p = win->DC.CursorPos;
    const ImRect bb(p, ImVec2(p.x + width, p.y + h));
    ImGui::ItemSize(bb, ImGui::GetStyle().FramePadding.y);
    if (!ImGui::ItemAdd(bb, tid)) return false;
    bool hovered = false, held = false;
    ImGui::ButtonBehavior(bb, tid, &hovered, &held, ImGuiButtonFlags_PressedOnClick);
    if (ImGui::IsItemDeactivated() && released) *released = true;
    const float knobR = Px(7);
    const float x0 = bb.Min.x + knobR, x1 = bb.Max.x - knobR;
    const double range = max - min;
    bool changed = false;
    auto setValue = [&](double nv) {
        nv = std::clamp(nv, min, max);
        if (step > 0.0) nv = std::clamp(min + std::round((nv - min) / step) * step, min, max);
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
        const double k = step > 0.0 ? step : range / 100.0;
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
            setValue(*v - k);
            if (released) *released = true;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
            setValue(*v + k);
            if (released) *released = true;
        }
    }

    ImDrawList* dl = win->DrawList;
    const float cy = std::round(bb.Min.y + h * 0.5f);
    const float th = std::max(2.0f, Px(4));
    const float t = range > 0.0 ? static_cast<float>(std::clamp((*v - min) / range, 0.0, 1.0)) : 0.0f;
    const float kx = x0 + (x1 - x0) * t;
    const float groove = std::max(4.0f, Px(6));
    InsetField(dl, ImVec2(x0 - S(1), cy - groove * 0.5f), ImVec2(x1 + S(1), cy + groove * 0.5f), groove * 0.5f);
    dl->AddRectFilled(ImVec2(x0, cy - th * 0.5f), ImVec2(kx, cy + th * 0.5f), Col(theme::Accent()), th * 0.5f);
    const ImVec4 knob = held ? theme::AccentPressed() : (hovered ? kWhite : theme::Text());
    dl->AddCircleFilled(ImVec2(kx + S(1), cy + S(1.5f)), knobR, Col(Alpha(kShadowDark, 0.45f)), 24);
    dl->AddCircleFilled(ImVec2(kx, cy), knobR, Col(knob), 24);
    ImGui::RenderNavCursor(bb, tid);
    return changed;
}

bool SliderBar(const char* id, double* v, double min, double max, double step, float width, bool* released)
{
    if (released) *released = false;
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    if (win->SkipItems) return false;
    const ImGuiID tid = ImGui::GetID(id);
    const float h = ControlH();
    const ImVec2 p = win->DC.CursorPos;
    const ImRect bb(p, ImVec2(p.x + width, p.y + h));
    ImGui::ItemSize(bb, ImGui::GetStyle().FramePadding.y);
    if (!ImGui::ItemAdd(bb, tid)) return false;
    bool hovered = false, held = false;
    ImGui::ButtonBehavior(bb, tid, &hovered, &held, ImGuiButtonFlags_PressedOnClick);
    if (ImGui::IsItemDeactivated() && released) *released = true;
    const float handleW = Px(12);
    const float x0 = bb.Min.x + handleW * 0.5f, x1 = bb.Max.x - handleW * 0.5f;
    const double range = max - min;
    bool changed = false;
    auto setValue = [&](double nv) {
        nv = std::clamp(nv, min, max);
        if (step > 0.0) nv = std::clamp(min + std::round((nv - min) / step) * step, min, max);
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
        const double k = step > 0.0 ? step : range / 100.0;
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
            setValue(*v - k);
            if (released) *released = true;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
            setValue(*v + k);
            if (released) *released = true;
        }
    }
    ImDrawList* dl = win->DrawList;
    const float t = range > 0.0 ? static_cast<float>(std::clamp((*v - min) / range, 0.0, 1.0)) : 0.0f;
    const float hx = std::round(x0 + (x1 - x0) * t);
    // A thin track with the filled part up to the handle, and a flat handle on it.
    const float trackH = Px(6);
    const float ty = std::round(bb.Min.y + (h - trackH) * 0.5f);
    const ImVec2 ta(bb.Min.x, ty), tb(bb.Max.x, ty + trackH);
    dl->AddRectFilled(ta, tb, Col(theme::Inset()), trackH * 0.5f);
    dl->AddRect(ta, tb, Col(Alpha(kWhite, 0.10f)), trackH * 0.5f);
    if (hx > ta.x + Px(1)) {
        const ImVec4 fill = hovered || held ? theme::AccentHover() : theme::AccentFill();
        dl->AddRectFilled(ta, ImVec2(hx, tb.y), Col(fill), trackH * 0.5f, ImDrawFlags_RoundCornersLeft);
    }
    const float handleH = Px(20);
    const ImVec2 ha(std::round(hx - handleW * 0.5f), std::round(bb.Min.y + (h - handleH) * 0.5f)), hb(ha.x + handleW, ha.y + handleH);
    dl->AddRectFilled(ImVec2(ha.x, ha.y + S(2.0f)), ImVec2(hb.x, hb.y + S(2.0f)), Col(Alpha(kShadowDark, 0.45f)), RadiusSm());
    dl->AddRectFilled(ha, hb, Col(held ? Mix(kWhite, theme::Accent(), 0.25f) : hovered ? kWhite : Mix(kWhite, theme::Bg(), 0.08f)), RadiusSm());
    ImGui::RenderNavCursor(bb, tid);
    return changed;
}

float OnOffW() { return Px(104); }

bool OnOff(const char* id, bool on)
{
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    if (win->SkipItems) return false;
    const ImGuiID gid = win->GetID(id);
    const float h = ControlH(), wdt = OnOffW();
    const ImVec2 pos = win->DC.CursorPos;
    const ImRect bb(pos, ImVec2(pos.x + wdt, pos.y + h));
    ImGui::ItemSize(bb, ImGui::GetStyle().FramePadding.y);
    if (!ImGui::ItemAdd(bb, gid)) return false;
    bool hovered = false, held = false;
    const bool pressed = ImGui::ButtonBehavior(bb, gid, &hovered, &held);
    const float half = wdt * 0.5f;
    const bool overOn = ImGui::GetIO().MousePos.x >= pos.x + half;
    // A click on the current side does nothing; anywhere else (or Space / Enter) flips it.
    const bool keyboard = pressed && !ImGui::IsMouseReleased(ImGuiMouseButton_Left);
    const bool flip = pressed && (keyboard || overOn != on);

    float* t = win->StateStorage.GetFloatRef(gid, on ? 1.0f : 0.0f);
    const float target = on ? 1.0f : 0.0f;
    const float step = ImGui::GetIO().DeltaTime * 10.0f;
    *t = (*t < target) ? std::min(target, *t + step) : std::max(target, *t - step);
    const float e = 1.0f - (1.0f - *t) * (1.0f - *t) * (1.0f - *t);   // cubic out

    ImDrawList* dl = win->DrawList;
    const float r = Radius();
    InsetField(dl, bb.Min, bb.Max, r);
    // The thumb slides between the halves; it is the accent when on.
    const float inset = Px(3);
    const float tw = half - inset;
    const ImVec2 ta(std::round(pos.x + inset + e * (wdt - inset * 2.0f - tw)), pos.y + inset), tb(ta.x + tw, pos.y + h - inset);
    const ImVec4 offThumb = Mix(theme::Surface2(), kWhite, hovered && !on ? 0.10f : 0.06f);
    const ImVec4 onThumb = hovered && on ? theme::AccentHover() : theme::AccentFill();
    const ImVec4 thumb = Mix(offThumb, onThumb, e);
    dl->AddRectFilled(ImVec2(ta.x, ta.y + S(1)), ImVec2(tb.x, tb.y + S(1)), Col(Alpha(kShadowDark, 0.35f)), r - inset);
    dl->AddRectFilled(ta, tb, Col(thumb), r - inset);
    ImFont* f = theme::F().body;
    ImFont* fb = theme::F().bodyBold;
    const float px = FontPx(f);
    auto label = [&](const char* text, float cx, bool current, bool accentSide) {
        ImFont* ff = current ? fb : f;
        ImVec4 c = current ? (accentSide ? theme::AccentInk() : theme::Text()) : theme::TextDim();
        if (!current && hovered) c = theme::TextMuted();
        dl->AddText(ff, px, ImVec2(std::round(cx - TextW(ff, text) * 0.5f), std::floor(pos.y + (h - px) * 0.5f)), Col(c), text);
    };
    label("Off", pos.x + half * 0.5f, e < 0.5f, false);
    label("On", pos.x + half * 1.5f, e >= 0.5f, true);
    ImGui::RenderNavCursor(bb, gid);
    return flip;
}

bool IconButton(const char* id, Icon icon, const char* tip, float size, bool active)
{
    const float d = size > 0.0f ? size : Px(36);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(d, d));
    const bool hov = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 c(p.x + d * 0.5f, p.y + d * 0.5f);
    // A square button with the control radius, like every other button.
    const ImVec2 q(p.x + d, p.y + d);
    const float r = Radius();
    dl->AddRectFilled(ImVec2(p.x, p.y + S(1.0f)), ImVec2(q.x, q.y + S(1.0f)), Col(Alpha(kShadowDark, 0.30f)), r);
    ImVec4 fill = held ? Mix(theme::Surface2(), kWhite, 0.01f) : (hov ? Mix(theme::Surface2(), kWhite, 0.08f) : theme::Surface2());
    if (active) fill = Alpha(theme::Accent(), hov ? 0.30f : 0.22f);
    dl->AddRectFilled(p, q, Col(fill), r);
    dl->AddRect(p, q, Col(Alpha(kWhite, hov ? 0.18f : 0.12f)), r);
    const ImVec4 ink = active ? Mix(theme::Accent(), kWhite, 0.2f) : (hov ? theme::Text() : theme::TextMuted());
    DrawIcon(dl, icon, c, Col(ink), Px(tok::kIconBox) + Px(2));
    if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (hov && tip && *tip) Tooltip(tip);
    ImGui::RenderNavCursor(ImRect(p, q), ImGui::GetItemID());
    return pressed;
}

bool IconToggle(const char* id, Icon off, Icon on, bool set, const char* tip, float size, bool shown, bool plate)
{
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    if (win->SkipItems) return false;
    const ImGuiID gid = win->GetID(id);
    const float d = size > 0.0f ? size : Px(24);
    const ImVec2 p = win->DC.CursorPos;
    const ImRect bb(p, ImVec2(p.x + d, p.y + d));
    ImGui::ItemSize(bb);
    if (!ImGui::ItemAdd(bb, gid)) return false;
    bool hovered = false, held = false;
    const bool pressed = ImGui::ButtonBehavior(bb, gid, &hovered, &held);
    const bool focused = ImGui::IsItemFocused() && ImGui::GetCurrentContext()->NavCursorVisible;
    if (shown || focused || hovered) {
        ImDrawList* dl = win->DrawList;
        const ImVec2 c(std::round(p.x + d * 0.5f), std::round(p.y + d * 0.5f));
        if (plate) {
            dl->AddRectFilled(bb.Min, bb.Max, Col(Alpha(theme::Bg(), hovered ? 0.92f : 0.78f)), Radius());
            dl->AddRect(bb.Min, bb.Max, Col(Alpha(kWhite, hovered ? 0.18f : 0.10f)), Radius());
        }
        const ImVec4 ink = set ? (hovered ? theme::AccentHover() : theme::Accent()) : (hovered ? theme::Text() : theme::TextMuted());
        DrawIcon(dl, set ? on : off, c, Col(ink), Px(tok::kIconBox));
    }
    if (hovered) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (tip && *tip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) Tooltip(tip);
    }
    ImGui::RenderNavCursor(bb, gid);
    return pressed;
}

bool BeginCombo(const char* id, const char* preview, bool previewMuted)
{
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    if (win->SkipItems) return false;
    const float wdt = ImGui::CalcItemWidth();
    const ImVec2 pos = win->DC.CursorPos;
    const float h = ImGui::GetFrameHeight();
    ImDrawList* dl = win->DrawList;
    const ImGuiStyle& st = ImGui::GetStyle();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Px(4), Px(4)));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, Radius());
    const bool open = ImGui::BeginCombo(id, nullptr, ImGuiComboFlags_NoArrowButton);
    ImGui::PopStyleVar(2);
    if (pos.y + h >= win->ClipRect.Min.y && pos.y <= win->ClipRect.Max.y)
        InsetEdges(dl, pos, ImVec2(pos.x + wdt, pos.y + h), st.FrameRounding);
    if (pos.y + h >= win->ClipRect.Min.y && pos.y <= win->ClipRect.Max.y) {
        const float icon = Px(tok::kIconBox);
        const float chevX = pos.x + wdt - st.FramePadding.x - icon * 0.5f;
        const float cy = std::round(pos.y + h * 0.5f);
        DrawIcon(dl, open ? Icon::ChevronUp : Icon::ChevronDown, ImVec2(chevX, cy), Col(open ? theme::Text() : theme::TextMuted()), icon);
        if (preview && *preview) {
            ImFont* f = ImGui::GetFont();
            const float px = ImGui::GetFontSize();
            const float maxW = wdt - st.FramePadding.x * 2.0f - icon - Px(4);
            const std::string t = EndEllipsis(f, preview, maxW);
            dl->AddText(f, px, ImVec2(pos.x + st.FramePadding.x, std::floor(pos.y + (h - px) * 0.5f)),
                        Col(previewMuted ? theme::TextMuted() : theme::Text()), t.c_str());
        }
    }
    return open;
}

void EndCombo() { ImGui::EndCombo(); }

bool ComboItem(const char* label, bool selected)
{
    const float rowH = Px(28);
    const ImVec2 p = ImGui::GetCursorScreenPos();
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
    const std::string t = EndEllipsis(f, label, right - p.x - padX * 2.0f - icon);
    dl->AddText(f, px, ImVec2(p.x + padX, std::floor(p.y + (rowH - px) * 0.5f)), Col(theme::Text()), t.c_str());
    if (selected) DrawIcon(dl, Icon::Check, ImVec2(right - padX - icon * 0.5f, std::round(p.y + rowH * 0.5f)), Col(theme::Accent()), icon);
    return pressed;
}

// ------------------------------------------------------------------ dialogs
bool BeginDialog(const char* id, const char* title, float width)
{
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(width > 0.0f ? width : Px(440), 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Px(tok::kSpace6), Px(tok::kSpace6)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, RadiusCard());
    ImGui::PushStyleColor(ImGuiCol_PopupBg, theme::Surface());
    ImGui::PushStyleColor(ImGuiCol_Border, Mix(theme::Border(), kWhite, 0.04f));
    const bool open = ImGui::BeginPopupModal(id, nullptr,
                                             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                                 ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
    if (open) PopupShadow();
    if (open && title && *title) {
        ImGui::PushFont(theme::F().heading);
        ImGui::TextUnformatted(title);
        ImGui::PopFont();
    }
    return open;
}

void DialogText(const char* text)
{
    ImGui::PushStyleColor(ImGuiCol_Text, theme::TextMuted());
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

DialogResult DialogActions(const char* confirmLabel, ButtonKind kind, const char* cancelLabel)
{
    ImGui::Dummy(ImVec2(0, Px(tok::kSpace2)));
    const float wCancel = ButtonW(cancelLabel);
    const float wConfirm = std::max(ButtonW(confirmLabel), Px(96));
    const float avail = ImGui::GetContentRegionAvail().x;
    const float total = wCancel + GapSm() + wConfirm;
    if (avail > total) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - total);
    DialogResult r = DialogResult::None;
    if (Button(cancelLabel, ButtonKind::Secondary, ImVec2(wCancel, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) r = DialogResult::Cancel;
    ImGui::SameLine(0.0f, GapSm());
    if (Button(confirmLabel, kind, ImVec2(wConfirm, 0.0f))) r = DialogResult::Confirm;
    if (r != DialogResult::None) ImGui::CloseCurrentPopup();
    return r;
}

void EndDialog() { ImGui::EndPopup(); }

}  // namespace paradox::ui::w
