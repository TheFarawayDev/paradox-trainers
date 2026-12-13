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
constexpr double kMarkIn = 0.0, kMarkLen = 0.45;
constexpr double kTraceIn = 0.3, kTraceLen = 0.95;
constexpr double kFreezeAt = 0.62;                 // share of the trace width where it goes flat
constexpr double kStatusIn = 1.05, kStatusLen = 0.35;
constexpr double kFadeIn = 1.75, kFadeLen = 0.45;  // the whole layer fades out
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

bool Splash::draw(double now, const std::string& status)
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

    render(t, fade, status);
    return true;
}

void Splash::drawAt(double t, const std::string& status) { render(t, Phase(t, kFadeIn, kFadeLen), status); }

void Splash::render(double t, double fade, const std::string& status)
{
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const float layer = 1.0f - static_cast<float>(fade);
    if (layer <= 0.0f) return;
    const ImVec2 o = vp->Pos, sz = vp->Size;
    dl->AddRectFilled(o, ImVec2(o.x + sz.x, o.y + sz.y), C(th::Bg(), layer));

    const float cx = std::round(o.x + sz.x * 0.5f), cy = std::round(o.y + sz.y * 0.5f);
    const float stageW = std::min(w::Px(420), sz.x - w::Px(64));
    const float stageH = w::Px(112);

    // ---- brand row: mark + name, settling 8 px upward
    const float m = Phase(t, kMarkIn, kMarkLen);
    ImFont* df = th::F().display;
    const float dpx = w::FontPx(df);
    const float mark = w::Px(44);
    const float nameW = w::TextW(df, "Paradox");
    const float rowW = mark + w::Px(16) + nameW;
    const float rowY = std::round(cy - stageH * 0.5f - w::Px(40) - mark + w::Px(8) * (1.0f - m));
    const float rowX = std::round(cx - rowW * 0.5f);
    {
        const float a = m * layer;
        const ImVec2 p(rowX, rowY);
        dl->AddRectFilled(p, ImVec2(p.x + mark, p.y + mark), C(th::Accent(), a), w::Radius());
        const ImVec2 c(p.x + mark * 0.5f, p.y + mark * 0.5f);
        const float rr = mark * 0.20f, d = mark * 0.11f, sw = std::max(1.5f, mark * 0.07f);
        dl->AddCircle(ImVec2(c.x - d, c.y), rr, C(th::AccentInk(), a), 24, sw);
        dl->AddCircle(ImVec2(c.x + d, c.y), rr, C(th::AccentInk(), a), 24, sw);
        dl->AddText(df, dpx, ImVec2(p.x + mark + w::Px(16), std::round(p.y + (mark - dpx) * 0.5f)), C(th::Text(), a), "Paradox");
    }

    // ---- stage: faint memory map with offsets
    const ImVec2 sa(std::round(cx - stageW * 0.5f), std::round(cy - stageH * 0.5f)), sb(sa.x + stageW, sa.y + stageH);
    const float mapA = Phase(t, 0.1, 0.5) * layer;
    ImFont* ms = th::F().monoSmall;
    const float mpx = w::FontPx(ms);
    static const char* kOffsets[] = {"+0x00", "+0x08", "+0x10", "+0x18"};
    const float labelW = w::TextW(ms, "+0x18") + w::Px(12);
    for (int i = 0; i < 4; ++i) {
        const float y = std::round(sa.y + stageH * (static_cast<float>(i) / 3.0f)) + 0.5f;
        dl->AddLine(ImVec2(sa.x + labelW, y), ImVec2(sb.x, y), C(w::Alpha(ImVec4(1, 1, 1, 1), 0.06f), mapA), 1.0f);
        dl->AddText(ms, mpx, ImVec2(sa.x, std::round(y - mpx * 0.5f)), C(th::TextMuted(), mapA * 0.7f), kOffsets[i]);
    }

    // ---- the trace, drawn left to right up to 'p'
    const float tx0 = sa.x + labelW + w::Px(8), tx1 = sb.x - w::Px(4);
    const float ty0 = sa.y + w::Px(6), ty1 = sb.y - w::Px(6);
    auto toScreen = [&](Pt q) { return ImVec2(tx0 + (tx1 - tx0) * q.x, ty0 + (ty1 - ty0) * q.y); };
    int n = 0;
    const Pt* pts = TracePoints(&n);
    const float p = Phase(t, kTraceIn, kTraceLen);
    const float headX = p;   // share of the width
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
        const float lineW = w::Px(2);
        dl->AddPolyline(line, k, C(th::Accent(), layer * (p > 0 ? 1.0f : 0.0f)), ImDrawFlags_None, lineW);
        const ImVec2 head = line[k - 1];
        dl->AddCircleFilled(head, w::Px(4), C(frozen ? th::Accent() : th::Text(), layer), 16);
    }

    // ---- the keycap press and the "frozen" label at the freeze point
    // The eased trace reaches the freeze point when 1 - (1 - x)^3 = kFreezeAt, x = 1 - cbrt(1 - kFreezeAt).
    const double freezeT = kTraceIn + kTraceLen * (1.0 - std::cbrt(1.0 - kFreezeAt));
    const float capIn = Phase(t, freezeT - 0.25, 0.3) * layer;
    const float press = t >= freezeT && t < freezeT + 0.18 ? 1.0f : 0.0f;
    const ImVec2 fp = toScreen(Pt{frozenAt, pts[n - 1].y});
    {
        const float capW = w::Px(36), capH = w::Px(26);
        const ImVec2 ka(std::round(fp.x - capW * 0.5f), std::round(sb.y + w::Px(16)));
        if (capIn > 0.0f) {
            // A dotted drop line from the freeze point to the key.
            for (float y = fp.y + w::Px(8); y < ka.y - w::Px(4); y += w::Px(6))
                dl->AddLine(ImVec2(fp.x, y), ImVec2(fp.x, y + w::Px(2)), C(th::TextMuted(), capIn * 0.6f), 1.0f);
            Keycap(dl, ka, ImVec2(ka.x + capW, ka.y + capH), "F5", press, capIn);
        }
    }
    if (frozen) {
        const float la = Phase(t, freezeT, 0.3) * layer;
        const char* label = "frozen at 9,999";
        const float lw = w::TextW(ms, label);
        dl->AddText(ms, mpx, ImVec2(std::round(std::min(tx1 - lw, fp.x + w::Px(12))), std::round(fp.y - mpx - w::Px(10))), C(th::Accent(), la),
                    label);
    }

    // ---- status line
    const float s = Phase(t, kStatusIn, kStatusLen) * layer;
    if (s > 0.0f && !status.empty()) {
        ImFont* sf = th::F().smallText;
        const float spx = w::FontPx(sf);
        const float sw = w::TextW(sf, status.c_str());
        const float y = std::round(sb.y + w::Px(16 + 26 + 3 + 24) + w::Px(4) * (1.0f - s / std::max(0.001f, layer)));
        dl->AddText(sf, spx, ImVec2(std::round(cx - sw * 0.5f), y), C(th::TextMuted(), s), status.c_str());
    }
}

}  // namespace paradox::app
