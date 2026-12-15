#include "splash.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>

#include "imgui.h"
#include "kit/kit.h"

namespace paradox::app {
namespace w = ui::w;
namespace th = ui::theme;

namespace {

// Timeline (seconds from the start).
constexpr double kMarkIn = 0.0, kMarkLen = 0.6;     // the mark's two lines draw themselves ...
constexpr double kMarkFly = 0.95;                   // ... while it flies in from the distance, turning
constexpr double kNameIn = 0.40, kLetterGap = 0.05, kLetterLen = 0.42;   // the name, a letter at a time
constexpr double kPanelIn = 0.20, kPanelLen = 0.85; // the panel stands up from the floor
constexpr double kTraceIn = 0.70, kTraceLen = 0.95;
constexpr double kFreezeAt = 0.62;                 // share of the trace width where it goes flat
constexpr double kStepsIn = 1.20, kStepGap = 0.18, kStepLen = 0.38;   // the checklist, one line after another
constexpr double kFadeIn = 2.25, kFadeLen = 0.65;  // the way out: the brand moves to the sidebar
// On the way out the panel and the list go first (they fly at the viewer), over a backdrop that is
// still solid; the backdrop then clears to show the app. The two never show through each other.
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

constexpr float kPi = 3.14159265f;
float Rad(float deg) { return deg * kPi / 180.0f; }
float PosMod(float v, float m)
{
    const float r = std::fmod(v, m);
    return r < 0.0f ? r + m : r;
}
// Repeatable scatter: the same numbers on every run, so a frame depends on its time alone.
float Hash(uint32_t i, uint32_t salt)
{
    uint32_t x = i * 0x9E3779B1u + salt * 0x85EBCA77u + 0x165667B1u;
    x ^= x >> 15;
    x *= 0x2C1B3C6Du;
    x ^= x >> 12;
    x *= 0x297A2D39u;
    x ^= x >> 15;
    return static_cast<float>(x & 0xFFFFFFu) / 16777216.0f;
}

// ---- the space the animation happens in
// Everything is laid out flat, in window pixels, exactly as it would be drawn in 2D, and given a
// depth: z runs away from the viewer and 0 is the window's own plane. A camera looks at the middle
// of the window; square on and in its place it shows the flat layout pixel for pixel.
struct P3 {
    float x, y, z;
};
struct Scene {
    ImVec2 c;         // the middle of the window
    float d;          // eye to window, in pixels (the smaller, the stronger the perspective)
    float sy, cy;     // yaw: the camera's swing around the middle, sine and cosine
    float sp, cp;     // pitch: how far it looks down
    float dolly;      // how far back from its place it still is
};
Scene MakeScene(ImVec2 c, float d, float yaw, float pitch, float dolly)
{
    return Scene{c, d, std::sin(yaw), std::cos(yaw), std::sin(pitch), std::cos(pitch), dolly};
}
P3 ToView(const Scene& s, P3 p)
{
    const float x = p.x - s.c.x, y = p.y - s.c.y;
    const float x1 = x * s.cy - p.z * s.sy, z1 = x * s.sy + p.z * s.cy;
    const float y1 = y * s.cp - z1 * s.sp, z2 = y * s.sp + z1 * s.cp;
    return P3{x1, y1, z2 + s.dolly};
}
float Scale(const Scene& s, float viewZ) { return s.d / std::max(s.d * 0.15f, s.d + viewZ); }
ImVec2 ToScreen(const Scene& s, P3 v)
{
    const float k = Scale(s, v.z);
    return ImVec2(s.c.x + v.x * k, s.c.y + v.y * k);
}

// A flat thing placed in that space: turned about its pivot (rx tips it back or forward, ry swings
// it like a door), pushed z away and moved dy down.
struct Pose {
    ImVec2 pivot;
    float rx = 0.0f, ry = 0.0f;
    float z = 0.0f, dy = 0.0f;
};
// 'lift' raises a point off the thing's surface, towards the viewer.
P3 Place(const Pose& s, ImVec2 p, float lift)
{
    const float x = p.x - s.pivot.x, y = p.y - s.pivot.y, z = -lift;
    const float cosY = std::cos(s.ry), sinY = std::sin(s.ry);
    const float x1 = x * cosY - z * sinY, z1 = x * sinY + z * cosY;
    const float cosX = std::cos(s.rx), sinX = std::sin(s.rx);
    const float y1 = y * cosX - z1 * sinX, z2 = y * sinX + z1 * cosX;
    return P3{s.pivot.x + x1, s.pivot.y + y1 + s.dy, s.z + z2};
}

// Moves everything drawn since 'from' (a draw list's vertex count) from the flat layout to where
// the camera sees it. Text and rounded shapes go along, being vertices like the rest.
void Warp(ImDrawList* dl, int from, const Scene& s, const Pose& pose, float lift = 0.0f)
{
    for (int i = from; i < dl->VtxBuffer.Size; ++i) {
        ImDrawVert& v = dl->VtxBuffer[i];
        v.pos = ToScreen(s, ToView(s, Place(pose, v.pos, lift)));
    }
}
// Darkens what was drawn since 'from' (the sides of a thing with thickness).
void Shade(ImDrawList* dl, int from, float k)
{
    for (int i = from; i < dl->VtxBuffer.Size; ++i) {
        const ImU32 c = dl->VtxBuffer[i].col;
        const ImU32 r = static_cast<ImU32>(static_cast<float>(c & 0xFF) * k), g = static_cast<ImU32>(static_cast<float>((c >> 8) & 0xFF) * k),
                    b = static_cast<ImU32>(static_cast<float>((c >> 16) & 0xFF) * k);
        dl->VtxBuffer[i].col = (c & 0xFF000000u) | (b << 16) | (g << 8) | r;
    }
}
// A line between two points in space, cut where it would pass behind the viewer.
void Line3(ImDrawList* dl, const Scene& s, P3 a, P3 b, ImU32 col, float thick)
{
    P3 va = ToView(s, a), vb = ToView(s, b);
    const float nearZ = -s.d * 0.7f;
    if (va.z < nearZ && vb.z < nearZ) return;
    const auto cut = [&](P3& in, const P3& other) {
        const float f = (nearZ - in.z) / (other.z - in.z);
        in = P3{in.x + (other.x - in.x) * f, in.y + (other.y - in.y) * f, nearZ};
    };
    if (va.z < nearZ) cut(va, vb);
    else if (vb.z < nearZ) cut(vb, va);
    dl->AddLine(ToScreen(s, va), ToScreen(s, vb), col, thick);
}

// The floor: a grid running off to the horizon, thin posts standing on some of its crossings, and
// (after the freeze) a ring spreading over it from under the panel. 'scroll' is how far the camera
// has flown over it.
struct FloorLook {
    float y;          // the floor's height in the window, at depth 0
    float cell;
    float scroll;
    float alpha;
    float grow;       // seconds since the start, for the posts rising
    float ringR, ringA;
};
constexpr int kFloorHalf = 22, kFloorNear = 8, kFloorFar = 26;   // cells either side, towards the viewer, away

void Floor(ImDrawList* dl, const Scene& s, const FloorLook& f)
{
    if (f.alpha <= 0.0f) return;
    const float zN = -f.cell * static_cast<float>(kFloorNear), zF = f.cell * static_cast<float>(kFloorFar);
    const float range = zF - zN, side = f.cell * static_cast<float>(kFloorHalf);
    const auto fade = [&](float x, float z) {
        const float away = Clamp01((zF - z) / (zF * 0.9f)), edge = Clamp01(1.0f - std::fabs(x - s.c.x) / side);
        return away * away * edge;
    };
    const ImVec4 lineCol = th::Sky();
    // Lines running away from the viewer, in pieces so they fade with distance.
    for (int i = -kFloorHalf; i <= kFloorHalf; ++i) {
        const float x = s.c.x + f.cell * static_cast<float>(i);
        for (int j = 0; j < kFloorNear + kFloorFar; j += 2) {
            const float z0 = zN + f.cell * static_cast<float>(j), z1 = z0 + f.cell * 2.0f;
            const float a = 0.17f * f.alpha * fade(x, (z0 + z1) * 0.5f);
            if (a > 0.004f) Line3(dl, s, P3{x, f.y, z0}, P3{x, f.y, z1}, C(lineCol, a), 1.0f);
        }
    }
    // Lines across, coming towards the viewer as the camera flies.
    const float off = PosMod(f.scroll, f.cell);
    for (int j = 1; j <= kFloorNear + kFloorFar; ++j) {
        const float z = zN + f.cell * static_cast<float>(j) - off;
        for (int i = -kFloorHalf; i < kFloorHalf; i += 4) {
            const float x0 = s.c.x + f.cell * static_cast<float>(i), x1 = x0 + f.cell * 4.0f;
            const float a = 0.17f * f.alpha * fade((x0 + x1) * 0.5f, z);
            if (a > 0.004f) Line3(dl, s, P3{x0, f.y, z}, P3{x1, f.y, z}, C(lineCol, a), 1.0f);
        }
    }
    // The ring.
    if (f.ringA > 0.0f) {
        const int seg = 72;
        for (int i = 0; i < seg; ++i) {
            const float a0 = 2.0f * kPi * static_cast<float>(i) / seg, a1 = 2.0f * kPi * static_cast<float>(i + 1) / seg;
            const P3 p0{s.c.x + std::cos(a0) * f.ringR, f.y, std::sin(a0) * f.ringR}, p1{s.c.x + std::cos(a1) * f.ringR, f.y, std::sin(a1) * f.ringR};
            const float a = f.ringA * f.alpha * Clamp01((zF - p0.z) / zF);
            Line3(dl, s, p0, p1, C(th::Accent(), 0.75f * a), w::Px(1.5f));
        }
    }
    // Posts: memory, somewhere out there. They rise as the camera arrives and light up when the
    // ring passes them.
    for (uint32_t i = 0; i < 72; ++i) {
        int ix = static_cast<int>(Hash(i, 1) * 30.0f) - 15;
        ix += ix < 0 ? -5 : 5;   // none in front of or behind the panel
        const float x = s.c.x + f.cell * static_cast<float>(ix);
        const float z = zN + PosMod(f.cell * std::floor(Hash(i, 2) * static_cast<float>(kFloorNear + kFloorFar)) - f.scroll, range);
        const float rise = Phase(f.grow, 0.15 + 0.55 * Hash(i, 4), 0.7);
        const float tall = (w::Px(22) + w::Px(130) * Hash(i, 3) * Hash(i, 3)) * rise;
        const float wrap = Clamp01((z - zN) / (f.cell * 2.0f));   // fades in where it re-enters, close by
        const float dist = std::sqrt((x - s.c.x) * (x - s.c.x) + z * z);
        const float lit = f.ringA * Clamp01(1.0f - std::fabs(dist - f.ringR) / w::Px(110));
        const float a = f.alpha * fade(x, z) * wrap * rise;
        if (a <= 0.004f) continue;
        const P3 foot{x, f.y, z}, top{x, f.y - tall, z};
        Line3(dl, s, foot, top, C(w::Mix(th::Sky(), th::Accent(), lit), a * (0.38f + 0.55f * lit)), 1.0f);
        const P3 tv = ToView(s, top);
        if (tv.z > -s.d * 0.6f) {
            const ImVec2 tp = ToScreen(s, tv);
            const float r = std::clamp(w::Px(2.5f) * Scale(s, tv.z), 1.0f, w::Px(4));
            dl->AddRectFilled(ImVec2(tp.x - r, tp.y - r), ImVec2(tp.x + r, tp.y + r), C(w::Mix(th::Sky(), th::Accent(), lit), a * (0.55f + 0.45f * lit)));
        }
    }
}

// Dust hanging in the space. It stands still over the floor, so it streaks while the camera moves
// fast (flying in at the start, diving through on the way out) and is points when it does not.
void Dust(ImDrawList* dl, const Scene& now, const Scene& before, ImVec2 size, float floorY, float cell, float scroll, float scrollBefore, float alpha)
{
    if (alpha <= 0.0f) return;
    const float zN = -cell * static_cast<float>(kFloorNear), zF = cell * static_cast<float>(kFloorFar), range = zF - zN;
    const float nearZ = -now.d * 0.6f;
    for (uint32_t i = 0; i < 90; ++i) {
        const float x = now.c.x + (Hash(i, 11) - 0.5f) * 2.4f * size.x;
        const float y = floorY - w::Px(12) - Hash(i, 12) * (size.y * 0.5f + (floorY - now.c.y));
        const float z = zN + PosMod(Hash(i, 13) * range - scroll, range);
        const float zb = z + (scroll - scrollBefore);   // where it was a moment ago
        const P3 v = ToView(now, P3{x, y, z}), vb = ToView(before, P3{x, y, zb});
        if (v.z < nearZ || vb.z < nearZ) continue;
        const float away = Clamp01((zF - z) / (zF * 0.8f)), close = Clamp01((v.z - nearZ) / (now.d * 0.25f));
        const float a = alpha * away * close * (0.25f + 0.45f * Hash(i, 14));
        if (a <= 0.01f) continue;
        const ImVec2 p = ToScreen(now, v), pb = ToScreen(before, vb);
        const float r = std::clamp(w::Px(1.3f) * Scale(now, v.z), 0.8f, w::Px(2.4f));
        const float len2 = (p.x - pb.x) * (p.x - pb.x) + (p.y - pb.y) * (p.y - pb.y);
        if (len2 > 4.0f) dl->AddLine(pb, p, C(th::Sky(), a * 0.55f), std::max(1.0f, r));
        dl->AddCircleFilled(p, r, C(th::Sky(), a), 8);
    }
}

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

bool Splash::showsBrand(double now) const
{
    if (start_ < 0) return false;
    return now - start_ < kFadeIn + kFadeLen && !(skipAt_ >= 0 && now - skipAt_ >= kSkipFade);
}

void Splash::drawAt(double t, const std::vector<std::string>& steps) { render(t, Phase(t, kFadeIn, kFadeLen), steps); }

void Splash::render(double t, double fade, const std::vector<std::string>& steps)
{
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const float out = static_cast<float>(fade);
    const float veil = 1.0f - Clamp01((out - kVeilFrom) / (1.0f - kVeilFrom));   // the backdrop and its floor
    const float layer = 1.0f - Clamp01(out / kContentOut);                       // the panel and the list
    if (out >= 1.0f) return;
    const ImVec2 o = vp->Pos, sz = vp->Size;
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, veil);
    w::Backdrop(dl, o, ImVec2(o.x + sz.x, o.y + sz.y), 0.8f);
    ImGui::PopStyleVar();
    const float cx = std::round(o.x + sz.x * 0.5f), cy = std::round(o.y + sz.y * 0.5f);

    const float stageW = std::min(w::Px(540), sz.x - w::Px(64));
    const float stageH = w::Px(168);
    const float headH = w::Px(64);   // the value and its name, above the trace
    const float panelPad = w::Px(20);
    const float stepsH = w::Px(3 * 24);
    const float blockH = w::Px(52) + w::Px(32) + stageH + panelPad * 2.0f + w::Px(24) + stepsH;
    const float top = std::round(cy - blockH * 0.5f);

    // ---- the camera. It flies in from behind and to one side, keeps swinging slowly round the
    // stage while the work is shown, and is square on again by the time the panel has gone, so
    // the brand lands in the sidebar exactly.
    const double freezeT = kTraceIn + kTraceLen * (1.0 - std::cbrt(1.0 - kFreezeAt));
    const float camK = layer;
    const float settle = Ease(t / 1.3);
    const float yaw = Rad(-26.0f + 16.0f * settle + 20.0f * Clamp01((t - 0.6) / (kFadeIn - 0.6))) * camK;
    const float pitch = Rad(9.0f - 6.0f * settle) * camK;
    const float eye = std::max(sz.x, sz.y) * 0.72f;
    const auto camAt = [&](double when) { return w::Px(760) * (1.0f - Ease(when / 1.15)) * camK; };
    const Scene sc = MakeScene(ImVec2(cx, cy), eye, yaw, pitch, camAt(t));
    const Pose flat{ImVec2(cx, cy)};

    // ---- the floor and the dust over it
    const float cell = w::Px(64);
    const float floorY = std::round(cy + blockH * 0.5f + w::Px(30));
    const float cruise = w::Px(60), dive = w::Px(1500);
    const float scroll = cruise * static_cast<float>(t) + dive * out;
    const float sceneIn = Phase(t, 0.0, 0.6);
    const float ring = Phase(t, freezeT, 1.0);
    {
        FloorLook f{};
        f.y = floorY;
        f.cell = cell;
        f.scroll = scroll;
        f.alpha = veil * sceneIn;
        f.grow = static_cast<float>(t);
        f.ringR = w::Px(40) + w::Px(1100) * ring;
        f.ringA = t >= freezeT ? (1.0f - ring) : 0.0f;
        Floor(dl, sc, f);
        // A moment ago, for the streaks.
        const double dt = 0.06;
        const Scene before = MakeScene(ImVec2(cx, cy), eye, yaw, pitch, camAt(t - dt));
        const float scrollBefore = cruise * static_cast<float>(t - dt) + dive * out * 0.8f;
        Dust(dl, sc, before, sz, floorY, cell, scroll, scrollBefore, veil * sceneIn);
    }

    // On the way out the panel and the list fly at the viewer and past.
    const float zoom = Clamp01(out / kContentOut);
    const float exitZ = -eye * 0.5f * zoom * zoom;

    // ---- brand row. The mark flies in turning, its two lines drawing themselves; the name's
    // letters stand up one after another. On the way out the row travels to where the sidebar
    // shows it (the mark turning over once on the way), so the app's own brand is exactly under it
    // when the layer is gone.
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
        // ... and at the top of the sidebar, where the window shows it (it leaves its own out until
        // this one has landed). A narrow window's sidebar has the mark alone.
        const w::Shell shell = w::ShellFor(o, sz);
        const float barMark = shell.markSize;
        const ImVec2 p1 = shell.markPos, n1 = shell.namePos;
        const float nameOut = shell.wide ? 1.0f : 1.0f - e;
        const ImVec2 p(p0.x + (p1.x - p0.x) * e, p0.y + (p1.y - p0.y) * e), np(n0.x + (n1.x - n0.x) * e, n0.y + (n1.y - n0.y) * e);
        const float size = mark + (barMark - mark) * e;
        {
            // The mark has thickness: the same lines again behind it, darker.
            const float fly = (1.0f - Ease(t / kMarkFly)) * camK;
            Pose mp{ImVec2(p.x + size * 0.5f, p.y + size * 0.5f)};
            mp.ry = -Rad(450.0f) * fly + 2.0f * kPi * e;
            mp.z = w::Px(900) * fly;
            const float drawn = Clamp01((t - kMarkIn) / kMarkLen);
            const float slice = w::Px(1.6f) * size / mark;
            const int slices = 5;
            const auto face = [&](int k) {
                const int v0 = dl->VtxBuffer.Size;
                w::BrandMarkAt(dl, p, size, 1.0f, drawn);
                if (k > 0) Shade(dl, v0, k == slices ? 0.62f : 0.42f);
                Warp(dl, v0, sc, mp, -slice * static_cast<float>(k));
            };
            if (std::cos(mp.ry + yaw) >= 0.0f)
                for (int k = slices; k >= 0; --k) face(k);
            else
                for (int k = 0; k <= slices; ++k) face(k);
        }
        if (e <= 0.0f) {
            // Each letter lies back, further off, and stands up into its place.
            float x = np.x;
            const char* name = "Paradox";
            for (int i = 0; name[i]; ++i) {
                const float a = Phase(t, kNameIn + kLetterGap * i, kLetterLen);
                const char ch[2] = {name[i], 0};
                const float cw = w::TextW(df, ch);
                if (a > 0.0f) {
                    const int v0 = dl->VtxBuffer.Size;
                    dl->AddText(df, dpx, ImVec2(x, np.y), C(th::Text(), a), ch);
                    Pose lp{ImVec2(x + cw * 0.5f, np.y + dpx * 0.82f)};
                    lp.rx = Rad(-84.0f) * (1.0f - a);
                    lp.z = w::Px(150) * (1.0f - a);
                    Warp(dl, v0, sc, lp);
                }
                x += cw;
            }
        } else {
            // Shrinking to the sidebar's size, the display face giving way to the brand's own.
            const float px = dpx + (bpx - dpx) * e;
            const int v0 = dl->VtxBuffer.Size;
            dl->AddText(df, px, np, C(th::Text(), (1.0f - e) * nameOut), "Paradox");
            dl->AddText(bf, px, np, C(th::Text(), e * nameOut), "Paradox");
            Warp(dl, v0, sc, flat);
        }
    }

    // ---- glass panel with the memory map. It starts lying on the floor, further back, and stands
    // up into its place. Pressing the key knocks it back a little.
    const float panelIn = Phase(t, kPanelIn, 0.4) * layer;
    const float stand = Phase(t, kPanelIn, kPanelLen);
    const ImVec2 pa(std::round(cx - stageW * 0.5f - panelPad), std::round(top + w::Px(52) + w::Px(32)));
    const ImVec2 pb(pa.x + stageW + panelPad * 2.0f, pa.y + stageH + panelPad * 2.0f);
    const double sinceFreeze = t - freezeT;
    const float kick = sinceFreeze >= 0.0 && sinceFreeze < 0.5 ? Clamp01(sinceFreeze / 0.05) * (1.0f - Ease(sinceFreeze / 0.5)) : 0.0f;
    Pose panel{ImVec2((pa.x + pb.x) * 0.5f, (pa.y + pb.y) * 0.5f)};
    panel.rx = Rad(-76.0f) * (1.0f - stand);
    panel.z = w::Px(440) * (1.0f - stand) + w::Px(34) * kick + exitZ;
    panel.dy = (floorY - w::Px(6) - panel.pivot.y) * (1.0f - stand);
    const float traceLift = w::Px(20);   // the trace floats this far off the panel

    // Its shadow on the floor.
    {
        const float a = panelIn * veil;
        const float rx = (pb.x - pa.x) * 0.56f, rz = w::Px(64);
        for (int band = 0; band < 4 && a > 0.0f; ++band) {
            const float grow = 1.0f - 0.22f * static_cast<float>(band);
            ImVec2 blob[28];
            for (int i = 0; i < 28; ++i) {
                const float ang = 2.0f * kPi * static_cast<float>(i) / 28.0f;
                blob[i] = ToScreen(sc, ToView(sc, P3{cx + std::cos(ang) * rx * grow, floorY, panel.z + std::sin(ang) * rz * grow}));
            }
            dl->AddConvexPolyFilled(blob, 28, C(ImVec4(0, 0, 0, 1), 0.10f * a));
        }
    }

    const ImVec2 sa(pa.x + panelPad, pa.y + panelPad), sb(sa.x + stageW, sa.y + stageH);
    const float mapA = Phase(t, kPanelIn + 0.1, 0.5) * layer;
    ImFont* nf = th::F().hero;        // the value
    ImFont* cf = th::F().smallText;   // its name and state
    const float npx = w::FontPx(nf), cpx = w::FontPx(cf);

    // The trace in the panel's own flat coordinates, drawn left to right up to 'headX'.
    const float tx0 = sa.x + w::Px(4), tx1 = sb.x - w::Px(60);
    const float ty0 = sa.y + headH + w::Px(6), ty1 = sb.y - w::Px(6);
    auto toScreen = [&](Pt q) { return ImVec2(tx0 + (tx1 - tx0) * q.x, ty0 + (ty1 - ty0) * q.y); };
    int n = 0;
    const Pt* pts = TracePoints(&n);
    const float headX = Phase(t, kTraceIn, kTraceLen);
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
    // The value the trace stands for: it climbs with the line and stops at 9,999.
    char valueText[16];
    {
        const float low = pts[0].y, high = pts[n - 1].y;
        const float headY = k > 0 ? (line[k - 1].y - ty0) / std::max(1.0f, ty1 - ty0) : low;   // 0 top .. 1 bottom
        const float climbed = Clamp01((low - headY) / (low - high));
        const int value = frozen ? 9999 : 1250 + static_cast<int>(climbed * 8749.0f);
        snprintf(valueText, sizeof(valueText), "%d,%03d", value / 1000, value % 1000);
    }
    const float capW = w::Px(40), capH = w::Px(28);
    const ImVec2 ka(std::round(sb.x - capW), std::round(sb.y - capH - w::Px(2)));
    const float capIn = Phase(t, freezeT - 0.25, 0.3) * layer;
    const float press = t >= freezeT && t < freezeT + 0.18 ? 1.0f : 0.0f;

    // On the panel's surface: the glass, the progress line, the map and what the trace casts on it.
    {
        const int v0 = dl->VtxBuffer.Size;
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, panelIn);
        w::RaisedShadow(dl, pa, pb, w::RadiusCard(), 1.0f);
        w::GlassPanel(dl, pa, pb, w::RadiusCard(), 0.78f);
        ImGui::PopStyleVar();
        // The flash round the edge when the value freezes.
        if (t >= freezeT) {
            const float fl = (1.0f - Phase(t, freezeT, 0.7)) * layer;
            if (fl > 0.0f) dl->AddRect(pa, pb, C(th::Accent(), 0.9f * fl), w::RadiusCard(), 0, w::Px(1.5f));
        }
        // Startup's progress runs along the panel's bottom edge.
        const float inset = w::RadiusCard();
        const float prog = Ease(t / kFadeIn);
        const float y = pb.y - w::Px(2);
        dl->AddRectFilled(ImVec2(pa.x + inset, y), ImVec2(pb.x - inset, pb.y), C(w::Alpha(th::Sky(), 0.10f), panelIn), w::Px(1));
        dl->AddRectFilled(ImVec2(pa.x + inset, y), ImVec2(pa.x + inset + (pb.x - pa.x - inset * 2.0f) * prog, pb.y), C(th::Accent(), panelIn), w::Px(1));
        // The value, the way a trainer shows it: its name, the number, and its state once frozen.
        dl->AddText(cf, cpx, ImVec2(sa.x, sa.y), C(th::TextMuted(), mapA), "Gold");
        const ImVec2 np(sa.x, std::round(sa.y + cpx + w::Px(6)));
        dl->AddText(nf, npx, np, C(frozen ? th::Sky() : th::Text(), mapA), valueText);
        if (frozen) {
            const float fa = Phase(t, freezeT, 0.3) * layer;
            const float fx = np.x + w::TextW(nf, "9,999") + w::Px(16), fy = std::round(np.y + (npx - cpx) * 0.5f + w::Px(2));
            dl->AddCircleFilled(ImVec2(fx + w::Px(3), fy + cpx * 0.5f), w::Px(3), C(th::Accent(), fa), 12);
            dl->AddText(cf, cpx, ImVec2(fx + w::Px(12), fy), C(th::Sky(), fa), "Frozen");
        }
        for (int i = 0; i < 4; ++i) {   // faint rows and columns: the grid under the trace
            const float ly = std::round(ty0 + (ty1 - ty0) * (static_cast<float>(i) / 3.0f)) + 0.5f;
            dl->AddLine(ImVec2(sa.x, ly), ImVec2(sb.x, ly), C(w::Alpha(th::Sky(), 0.08f), mapA), 1.0f);
        }
        for (int i = 1; i < 8; ++i) {
            const float x = std::round(sa.x + stageW * static_cast<float>(i) / 8.0f) + 0.5f;
            dl->AddLine(ImVec2(x, ty0), ImVec2(x, ty1), C(w::Alpha(th::Sky(), 0.05f), mapA), 1.0f);
        }
        if (k >= 2) {
            // The ground under the trace, lit faintly, and the trace's shadow.
            const ImDrawListFlags keep = dl->Flags;
            dl->Flags &= ~ImDrawListFlags_AntiAliasedFill;   // the pieces share edges
            for (int i = 0; i + 1 < k; ++i)
                dl->AddQuadFilled(line[i], line[i + 1], ImVec2(line[i + 1].x, sb.y), ImVec2(line[i].x, sb.y), C(th::Accent(), 0.07f * layer));
            dl->Flags = keep;
            ImVec2 cast[24];
            for (int i = 0; i < k; ++i) cast[i] = ImVec2(line[i].x, line[i].y + w::Px(5));
            dl->AddPolyline(cast, k, C(ImVec4(0, 0, 0, 1), 0.38f * layer), ImDrawFlags_None, w::Px(3));
        }
        if (capIn > 0.0f)   // the key's shadow
            dl->AddRectFilled(ImVec2(ka.x + w::Px(1), ka.y + w::Px(6)), ImVec2(ka.x + capW + w::Px(1), ka.y + capH + w::Px(7)), C(ImVec4(0, 0, 0, 1), 0.40f * capIn),
                              w::RadiusSm());
        Warp(dl, v0, sc, panel);
    }

    // Floating off the panel: the trace, its head, the label and the flash where it froze.
    const ImVec2 fp = toScreen(Pt{frozenAt, pts[n - 1].y});
    {
        const int v0 = dl->VtxBuffer.Size;
        if (k >= 2) {
            // A soft wide stroke under the line, then the line.
            dl->AddPolyline(line, k, C(th::Accent(), 0.18f * layer), ImDrawFlags_None, w::Px(6));
            dl->AddPolyline(line, k, C(th::Accent(), layer), ImDrawFlags_None, w::Px(2));
            const ImVec2 head = line[k - 1];
            dl->AddCircleFilled(head, w::Px(7), C(th::Accent(), 0.2f * layer), 16);
            dl->AddCircleFilled(head, w::Px(4), C(frozen ? th::Sky() : th::Text(), layer), 16);
        }
        if (frozen) {
            const float flash = Phase(t, freezeT, 0.45);
            if (flash < 1.0f) dl->AddCircle(fp, w::Px(4) + w::Px(18) * flash, C(th::Accent(), (1.0f - flash) * layer), 24, w::Px(1.5f));
        }
        Warp(dl, v0, sc, panel, traceLift);
    }

    // The key stands off the panel and goes down when pressed.
    if (capIn > 0.0f) {
        const int v0 = dl->VtxBuffer.Size;
        Keycap(dl, ka, ImVec2(ka.x + capW, ka.y + capH), "F5", press, capIn);
        Warp(dl, v0, sc, panel, w::Px(3) + w::Px(11) * (1.0f - press));
    }

    // ---- the checklist: what startup did, each line swinging in from behind like a door
    ImFont* sf = th::F().body;
    const float spx = w::FontPx(sf);
    const float listY = pb.y + w::Px(24);
    float listW = 0.0f;
    for (const std::string& s : steps) listW = std::max(listW, w::Px(24) + w::TextW(sf, s.c_str()));
    const float lx = std::round(cx - listW * 0.5f);
    for (size_t i = 0; i < steps.size() && i < 4; ++i) {
        const float in = Phase(t, kStepsIn + kStepGap * static_cast<double>(i), kStepLen);
        const float a = in * layer;
        if (a <= 0.0f) continue;
        const float y = std::round(listY + w::Px(24) * static_cast<float>(i));
        const ImVec2 c(lx + w::Px(8), y + spx * 0.5f + w::Px(1));
        const int v0 = dl->VtxBuffer.Size;
        dl->AddRectFilled(ImVec2(c.x - w::Px(8), c.y - w::Px(8)), ImVec2(c.x + w::Px(8), c.y + w::Px(8)), C(th::AccentFill(), 0.30f * a), w::RadiusSm());
        w::DrawIcon(dl, w::Icon::Check, c, C(th::Accent(), a), w::Px(14));
        dl->AddText(sf, spx, ImVec2(lx + w::Px(24), y), C(i + 1 == steps.size() ? th::Text() : th::TextMuted(), a), steps[i].c_str());
        Pose lp{ImVec2(lx, c.y)};
        lp.ry = Rad(70.0f) * (1.0f - in);
        lp.z = exitZ;
        Warp(dl, v0, sc, lp);
    }
}

}  // namespace paradox::app
