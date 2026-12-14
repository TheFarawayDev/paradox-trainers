#include "splash.h"

#include <algorithm>
#include <cmath>

#include "imgui.h"
#include "kit/kit.h"

namespace paradox::app {
namespace w = ui::w;
namespace th = ui::theme;

namespace {

// Timeline (seconds from the start).
constexpr double kMarkIn = 0.0, kMarkLen = 0.75;    // the mark's two lines draw themselves
constexpr double kNameIn = 0.30, kLetterGap = 0.045, kLetterLen = 0.34;   // the name, a letter at a time
constexpr double kTraceIn = 0.45, kTraceLen = 0.95;
constexpr double kFreezeAt = 0.62;                 // share of the trace width where it goes flat
constexpr double kStepsIn = 1.1, kStepGap = 0.2, kStepLen = 0.3;   // the checklist, one line after another
constexpr double kFadeIn = 2.2, kFadeLen = 0.6;    // the way out: the brand moves to the title bar
// On the way out the panel and the list go first, over a backdrop that is still solid; the
// backdrop then clears to show the app. The two never show through each other.
constexpr float kContentOut = 0.40f;   // share of the way out by which the panel and list are gone
constexpr float kVeilFrom = 0.30f;     // share of the way out at which the backdrop starts to clear
constexpr double kSkipFade = 0.22;

float Clamp01(double v) { return static_cast<float>(std::min(1.0, std::max(0.0, v))); }
// The one easing curve.
float Ease(double v)
{
    const float x = Clamp01(v);
    return 1.0f - (1.0f - x) * (1.0f - x) * (1.0f - x);
}
float Phase(double t, double in, double len) { return Ease((t - in) / len); }

ImVec4 A(ImVec4 c, float a) { return ImVec4(c.x, c.y, c.z, c.w * a); }
ImU32 C(ImVec4 c, float a) { return ImGui::ColorConvertFloat4ToU32(A(c, a)); }

// The trace in unit coordinates (x 0..1 left to right, y 0..1 top to bottom): a jagged climb to the
// freeze point, then flat.
struct Pt {
    float x, y;
};
const Pt* TracePoints(int* count)
{
    static Pt pts[24];
    static int n = 0;
    if (n == 0) {
        static constexpr float kJitter[] = {0.0f, 0.9f, -0.6f, 0.4f, -1.0f, 0.7f, -0.3f, 0.8f, -0.7f, 0.2f, -0.4f, 0.5f, 0.0f};
        const int climb = 13;
        for (int i = 0; i < climb; ++i) {
            const float u = static_cast<float>(i) / static_cast<float>(climb - 1);
            const float base = 0.86f - 0.66f * std::pow(u, 0.85f);
            const float j = (i == 0 || i == climb - 1) ? 0.0f : kJitter[i] * 0.07f;
            pts[n++] = Pt{u * static_cast<float>(kFreezeAt), base + j};
        }
        const float last = pts[n - 1].y;
        pts[n++] = Pt{1.0f, last};
    }
    *count = n;
    return pts;
}

void Keycap(ImDrawList* dl, ImVec2 a, ImVec2 b, const char* label, float press, float alpha)
{
    const float r = w::RadiusSm();
    const float depth = std::round(w::Px(3) * (1.0f - press));
    // Base (the key's side) and top.
    dl->AddRectFilled(ImVec2(a.x, a.y + w::Px(3)), ImVec2(b.x, b.y + w::Px(3)), C(th::Bg(), alpha), r);
    dl->AddRectFilled(ImVec2(a.x, a.y + w::Px(3) - depth), ImVec2(b.x, b.y + w::Px(3) - depth), C(th::Surface2(), alpha), r);
    dl->AddRect(ImVec2(a.x, a.y + w::Px(3) - depth), ImVec2(b.x, b.y + w::Px(3) - depth), C(w::Alpha(th::Accent(), 0.55f + 0.45f * press), alpha), r,
                0, 1.0f);
    ImFont* f = th::F().mono;
    const float px = w::FontPx(f);
    const float tw = w::TextW(f, label);
    dl->AddText(f, px, ImVec2(std::round((a.x + b.x - tw) * 0.5f), std::round((a.y + b.y - px) * 0.5f + w::Px(3) - depth)),
                C(th::Text(), alpha), label);
}

}  // namespace

void Splash::start(double now)
{
    start_ = now;
    skipAt_ = -1;
}

bool Splash::draw(double now, const std::vector<std::string>& steps)
{
    if (start_ < 0) return false;
    const double t = now - start_;
    double fade = Phase(t, kFadeIn, kFadeLen);
    if (skipAt_ >= 0) fade = std::max(fade, static_cast<double>(Ease((now - skipAt_) / kSkipFade)));
    if (t >= kFadeIn + kFadeLen || (skipAt_ >= 0 && now - skipAt_ >= kSkipFade)) {
        start_ = -1;
        return false;
    }

    // Swallow input while it shows; a click or a key skips it.
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    ImGui::SetNextWindowFocus();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("##splash", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoNav);
    ImGui::PopStyleVar();
    ImGui::InvisibleButton("##skip", vp->Size);
    const bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left) || ImGui::IsItemClicked(ImGuiMouseButton_Right);
    bool key = false;
    for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END && !key; ++k)
        if (k < ImGuiKey_MouseLeft && ImGui::IsKeyPressed(static_cast<ImGuiKey>(k), false)) key = true;
    if ((clicked || key) && skipAt_ < 0 && t > 0.15) skipAt_ = now;
    ImGui::End();

    render(t, fade, steps);
    return true;
}

void Splash::drawAt(double t, const std::vector<std::string>& steps) { render(t, Phase(t, kFadeIn, kFadeLen), steps); }

void Splash::render(double t, double fade, const std::vector<std::string>& steps)
{
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const float out = static_cast<float>(fade);
    const float veil = 1.0f - Clamp01((out - kVeilFrom) / (1.0f - kVeilFrom));   // the backdrop and its grid
    const float layer = 1.0f - Clamp01(out / kContentOut);                       // the panel and the list
    if (out >= 1.0f) return;
    const ImVec2 o = vp->Pos, sz = vp->Size;
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, veil);
    w::Backdrop(dl, o, ImVec2(o.x + sz.x, o.y + sz.y), 0.8f);
    ImGui::PopStyleVar();
    const float cx = std::round(o.x + sz.x * 0.5f), cy = std::round(o.y + sz.y * 0.5f);
    // On the way out the panel and the list sink a little as they fade; the brand goes the other
    // way, up to its place in the title bar.
    const float lift = -std::round(w::Px(10) * static_cast<float>(fade));

    // ---- the grid, opening out from the middle
    {
        const float maxR = std::max(sz.x, sz.y) * 0.55f;
        const float reveal = maxR * 1.4f * Phase(t, 0.05, 1.1);
        const ImVec2 ga(std::max(o.x, cx - reveal), std::max(o.y, cy - reveal)), gb(std::min(o.x + sz.x, cx + reveal), std::min(o.y + sz.y, cy + reveal));
        if (gb.x > ga.x && gb.y > ga.y) {
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, veil);
            w::PageGrid(dl, ga, gb, w::Px(32), ImVec2(cx, cy - w::Px(40)));
            ImGui::PopStyleVar();
        }
    }

    const float stageW = std::min(w::Px(460), sz.x - w::Px(64));
    const float stageH = w::Px(112);
    const float panelPad = w::Px(20);
    const float stepsH = w::Px(3 * 24);
    const float blockH = w::Px(52) + w::Px(32) + stageH + panelPad * 2.0f + w::Px(24) + stepsH;
    const float top = std::round(cy - blockH * 0.5f - lift);

    // ---- brand row. The mark's two lines draw themselves, the name comes in a letter at a time.
    // On the way out the row travels to where the title bar shows it, so the app's own brand is
    // exactly under it when the layer is gone.
    ImFont* df = th::F().display;
    ImFont* bf = th::F().brand;
    const float dpx = w::FontPx(df), bpx = w::FontPx(bf);
    const float mark = w::Px(52);
    const float nameW = w::TextW(df, "Paradox");
    const float rowW = mark + w::Px(16) + nameW;
    {
        const float e = static_cast<float>(fade);
        // In the middle of the window ...
        const ImVec2 p0(std::round(cx - rowW * 0.5f), std::round(cy - blockH * 0.5f));
        const ImVec2 n0(p0.x + mark + w::Px(16), std::round(p0.y + (mark - dpx) * 0.5f));
        // ... and in the title bar (the same numbers as the windows' drawTitleBar).
        const float barH = w::Px(56), barMark = w::Px(28);
        const ImVec2 p1(o.x + w::Px(16), o.y + std::round((barH - barMark) * 0.5f));
        const ImVec2 n1(p1.x + barMark + w::Px(12), std::floor(o.y + (barH - bpx) * 0.5f));
        if (e > 0.0f) {
            // Cover the title bar's own brand while this one is on its way there.
            const ImVec4 bar = w::Mix(th::Bg(), th::BgLift(), 0.92f);
            dl->AddRectFilled(ImVec2(o.x + w::Px(4), o.y + w::Px(4)), ImVec2(n1.x + w::TextW(bf, "Paradox") + w::Px(12), o.y + barH - w::Px(4)), C(bar, 1.0f));
        }
        const ImVec2 p(p0.x + (p1.x - p0.x) * e, p0.y + (p1.y - p0.y) * e), np(n0.x + (n1.x - n0.x) * e, n0.y + (n1.y - n0.y) * e);
        const float size = mark + (barMark - mark) * e;
        w::BrandMarkAt(dl, p, size, 1.0f, Clamp01((t - kMarkIn) / kMarkLen));
        if (e <= 0.0f) {
            // Letters rise 8 px into place, one after another.
            float x = np.x;
            const char* name = "Paradox";
            for (int i = 0; name[i]; ++i) {
                const float a = Phase(t, kNameIn + kLetterGap * i, kLetterLen);
                const char ch[2] = {name[i], 0};
                if (a > 0.0f) dl->AddText(df, dpx, ImVec2(x, std::round(np.y + w::Px(8) * (1.0f - a))), C(th::Text(), a), ch);
                x += w::TextW(df, ch);
            }
        } else {
            // Shrinking to the title bar's size, the display face giving way to the bar's own.
            const float px = dpx + (bpx - dpx) * e;
            dl->AddText(df, px, np, C(th::Text(), 1.0f - e), "Paradox");
            dl->AddText(bf, px, np, C(th::Text(), e), "Paradox");
        }
    }

    // ---- glass panel with the memory map
    const float panelIn = Phase(t, 0.15, 0.5) * layer;
    const ImVec2 pa(std::round(cx - stageW * 0.5f - panelPad), std::round(top + w::Px(52) + w::Px(32) + w::Px(6) * (1.0f - panelIn)));
    const ImVec2 pb(pa.x + stageW + panelPad * 2.0f, pa.y + stageH + panelPad * 2.0f);
    {
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, panelIn);
        w::RaisedShadow(dl, pa, pb, w::RadiusCard(), 1.0f);
        w::GlassPanel(dl, pa, pb, w::RadiusCard(), 0.78f);
        ImGui::PopStyleVar();
        // Startup's progress runs along the panel's bottom edge.
        const float inset = w::RadiusCard();
        const float prog = Ease(t / kFadeIn);
        const float y = pb.y - w::Px(2);
        dl->AddRectFilled(ImVec2(pa.x + inset, y), ImVec2(pb.x - inset, pb.y), C(w::Alpha(th::Sky(), 0.10f), panelIn), w::Px(1));
        dl->AddRectFilled(ImVec2(pa.x + inset, y), ImVec2(pa.x + inset + (pb.x - pa.x - inset * 2.0f) * prog, pb.y), C(th::Accent(), panelIn), w::Px(1));
    }
    const ImVec2 sa(pa.x + panelPad, pa.y + panelPad), sb(sa.x + stageW, sa.y + stageH);
    const float mapA = Phase(t, 0.2, 0.5) * layer;
    ImFont* ms = th::F().monoSmall;
    const float mpx = w::FontPx(ms);
    static const char* kOffsets[] = {"+0x00", "+0x08", "+0x10", "+0x18"};
    const float labelW = w::TextW(ms, "+0x18") + w::Px(12);
    for (int i = 0; i < 4; ++i) {
        const float y = std::round(sa.y + stageH * (static_cast<float>(i) / 3.0f)) + 0.5f;
        dl->AddLine(ImVec2(sa.x + labelW, y), ImVec2(sb.x, y), C(w::Alpha(th::Sky(), 0.10f), mapA), 1.0f);
        dl->AddText(ms, mpx, ImVec2(sa.x, std::round(y - mpx * 0.5f)), C(th::TextMuted(), mapA * 0.75f), kOffsets[i]);
    }
    for (int i = 1; i < 8; ++i) {   // faint columns: the grid inside the map
        const float x = std::round(sa.x + labelW + (stageW - labelW) * static_cast<float>(i) / 8.0f) + 0.5f;
        dl->AddLine(ImVec2(x, sa.y), ImVec2(x, sb.y), C(w::Alpha(th::Sky(), 0.05f), mapA), 1.0f);
    }

    // ---- the trace, drawn left to right up to 'p'
    const float tx0 = sa.x + labelW + w::Px(8), tx1 = sb.x - w::Px(60);
    const float ty0 = sa.y + w::Px(6), ty1 = sb.y - w::Px(6);
    auto toScreen = [&](Pt q) { return ImVec2(tx0 + (tx1 - tx0) * q.x, ty0 + (ty1 - ty0) * q.y); };
    int n = 0;
    const Pt* pts = TracePoints(&n);
    const float p = Phase(t, kTraceIn, kTraceLen);
    const float headX = p;
    ImVec2 line[24];
    int k = 0;
    for (int i = 0; i < n; ++i) {
        if (pts[i].x <= headX) {
            line[k++] = toScreen(pts[i]);
            continue;
        }
        if (i > 0) {
            const Pt a = pts[i - 1], b = pts[i];
            const float f = (headX - a.x) / std::max(1e-5f, b.x - a.x);
            line[k++] = toScreen(Pt{headX, a.y + (b.y - a.y) * f});
        }
        break;
    }
    const float frozenAt = static_cast<float>(kFreezeAt);
    const bool frozen = headX >= frozenAt;
    if (k >= 2) {
        // A soft wide stroke under the line, then the line.
        dl->AddPolyline(line, k, C(th::Accent(), 0.18f * layer), ImDrawFlags_None, w::Px(6));
        dl->AddPolyline(line, k, C(th::Accent(), layer), ImDrawFlags_None, w::Px(2));
        const ImVec2 head = line[k - 1];
        dl->AddCircleFilled(head, w::Px(7), C(th::Accent(), 0.2f * layer), 16);
        dl->AddCircleFilled(head, w::Px(4), C(frozen ? th::Sky() : th::Text(), layer), 16);
    }

    // ---- the keycap press and the "frozen" label at the freeze point (inside the panel, right)
    const double freezeT = kTraceIn + kTraceLen * (1.0 - std::cbrt(1.0 - kFreezeAt));
    const float capIn = Phase(t, freezeT - 0.25, 0.3) * layer;
    const float press = t >= freezeT && t < freezeT + 0.18 ? 1.0f : 0.0f;
    const ImVec2 fp = toScreen(Pt{frozenAt, pts[n - 1].y});
    {
        const float capW = w::Px(40), capH = w::Px(28);
        const ImVec2 ka(std::round(sb.x - capW), std::round(sb.y - capH - w::Px(2)));
        if (capIn > 0.0f) Keycap(dl, ka, ImVec2(ka.x + capW, ka.y + capH), "F5", press, capIn);
    }
    if (frozen) {
        const float la = Phase(t, freezeT, 0.3) * layer;
        const char* label = "frozen at 9,999";
        const float lw = w::TextW(ms, label);
        dl->AddText(ms, mpx, ImVec2(std::round(std::min(tx1 - lw, fp.x + w::Px(12))), std::round(fp.y - mpx - w::Px(10))), C(th::Sky(), la), label);
        // A flash ring where it froze.
        const float ring = Phase(t, freezeT, 0.45);
        if (ring < 1.0f) dl->AddCircle(fp, w::Px(4) + w::Px(14) * ring, C(th::Accent(), (1.0f - ring) * layer), 24, w::Px(1.5f));
    }

    // ---- the checklist: what startup did, one line after another
    ImFont* sf = th::F().body;
    const float spx = w::FontPx(sf);
    const float listY = pb.y + w::Px(24);
    float listW = 0.0f;
    for (const std::string& s : steps) listW = std::max(listW, w::Px(24) + w::TextW(sf, s.c_str()));
    const float lx = std::round(cx - listW * 0.5f);
    for (size_t i = 0; i < steps.size() && i < 4; ++i) {
        const float a = Phase(t, kStepsIn + kStepGap * static_cast<double>(i), kStepLen) * layer;
        if (a <= 0.0f) continue;
        // Each line slides in 10 px from the left; its tick sits on a small tinted square.
        const float in = a / std::max(0.001f, layer);
        const float y = std::round(listY + w::Px(24) * static_cast<float>(i));
        const float sx = std::round(lx - w::Px(10) * (1.0f - in));
        const ImVec2 c(sx + w::Px(8), y + spx * 0.5f + w::Px(1));
        dl->AddRectFilled(ImVec2(c.x - w::Px(8), c.y - w::Px(8)), ImVec2(c.x + w::Px(8), c.y + w::Px(8)), C(th::AccentFill(), 0.30f * a), w::RadiusSm());
        w::DrawIcon(dl, w::Icon::Check, c, C(th::Accent(), a), w::Px(14));
        dl->AddText(sf, spx, ImVec2(sx + w::Px(24), y), C(i + 1 == steps.size() ? th::Text() : th::TextMuted(), a), steps[i].c_str());
    }
}

}  // namespace paradox::app
