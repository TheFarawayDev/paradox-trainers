#include "frame.h"

#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>

#include "imgui.h"
#include "kit.h"

namespace paradox::ui::frame {

namespace {

// Logical pixels.
constexpr float kStripH = 36.0f;
constexpr float kButtonW = 40.0f, kButtonH = 26.0f, kButtonGap = 2.0f, kButtonsRight = 12.0f;

struct State {
    float strip = 0.0f;             // the strip's height in client pixels (0 until the first frame)
    ImVec2 a[3], b[3];              // the buttons, in client pixels
    Action kind[3] = {Action::None, Action::None, Action::None};
    int count = 0;
    bool popup = false;             // a menu or dialog is open: the strip does not drag then
    int pressed = -1;               // the button the mouse went down on
    bool maxPressed = false;        // the same for the maximize button, which Windows reports itself
    bool maxClicked = false;
    float hover[3] = {0.0f, 0.0f, 0.0f};
};
State g;

int FrameY(HWND hwnd)
{
    const UINT dpi = GetDpiForWindow(hwnd);
    return GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
}

int ButtonAt(float x, float y)
{
    for (int i = 0; i < g.count; ++i)
        if (x >= g.a[i].x && x < g.b[i].x && y >= g.a[i].y && y < g.b[i].y) return i;
    return -1;
}

// A taskbar set to hide itself slides in when the mouse reaches its edge of the screen, but not
// under a window whose client area covers the whole monitor. A maximized window therefore leaves
// it a sliver on that edge.
void LeaveRoomForHiddenTaskbar(HWND hwnd, RECT& client)
{
    APPBARDATA state{};
    state.cbSize = sizeof(state);
    if ((SHAppBarMessage(ABM_GETSTATE, &state) & ABS_AUTOHIDE) == 0) return;
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) return;
    const auto hidden = [&](UINT edge) {
        APPBARDATA bar{};
        bar.cbSize = sizeof(bar);
        bar.uEdge = edge;
        bar.rc = mi.rcMonitor;
        return SHAppBarMessage(ABM_GETAUTOHIDEBAREX, &bar) != 0;
    };
    constexpr LONG sliver = 2;
    if (hidden(ABE_TOP)) client.top += sliver;
    if (hidden(ABE_BOTTOM)) client.bottom -= sliver;
    if (hidden(ABE_LEFT)) client.left += sliver;
    if (hidden(ABE_RIGHT)) client.right -= sliver;
}

bool Resizable(HWND hwnd) { return (GetWindowLongW(hwnd, GWL_STYLE) & WS_THICKFRAME) != 0 && !IsZoomed(hwnd); }

void DrawMark(ImDrawList* dl, Action kind, bool maximized, ImVec2 c, ImU32 col)
{
    const float h = w::Px(5);
    const float t = std::max(1.0f, std::round(w::Px(1)));
    c = ImVec2(std::floor(c.x), std::floor(c.y));
    switch (kind) {
    case Action::Minimize:
        dl->AddRectFilled(ImVec2(c.x - h, c.y), ImVec2(c.x + h, c.y + t), col);
        break;
    case Action::Maximize:
        if (!maximized) {
            dl->AddRect(ImVec2(c.x - h, c.y - h), ImVec2(c.x + h, c.y + h), col, w::Px(1.5f), 0, t);
        } else {
            const float o = w::Px(2);
            dl->AddRect(ImVec2(c.x - h, c.y - h + o), ImVec2(c.x + h - o, c.y + h), col, w::Px(1.5f), 0, t);
            const ImVec2 back[4] = {ImVec2(c.x - h + o + 0.5f, c.y - h + 0.5f), ImVec2(c.x + h - 0.5f, c.y - h + 0.5f),
                                    ImVec2(c.x + h - 0.5f, c.y + h - o - 0.5f), ImVec2(c.x + h - o + 0.5f, c.y + h - o - 0.5f)};
            dl->AddLine(ImVec2(back[0].x, back[0].y + o - 0.5f), back[0], col, t);
            dl->AddPolyline(back, 3, col, 0, t);
            dl->AddLine(back[2], back[3], col, t);
        }
        break;
    case Action::Close:
        dl->AddLine(ImVec2(c.x - h, c.y - h), ImVec2(c.x + h, c.y + h), col, t * 1.1f);
        dl->AddLine(ImVec2(c.x + h, c.y - h), ImVec2(c.x - h, c.y + h), col, t * 1.1f);
        break;
    default:
        break;
    }
}

}  // namespace

void Enable() { w::SetTopStrip(kStripH); }

void Apply(HWND hwnd)
{
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
    // Rounded corners with a navy edge, on Windows 11. Windows 10 has neither setting and keeps
    // its square window; the calls then fail and change nothing.
    const DWORD corners = 2;   // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &corners, sizeof(corners));
    const COLORREF edge = RGB(0x1A, 0x2B, 0x47);
    DwmSetWindowAttribute(hwnd, 34 /* DWMWA_BORDER_COLOR */, &edge, sizeof(edge));
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

SIZE WindowSizeFor(HWND hwnd, int clientW, int clientH)
{
    // Windows' borders at the sides and the bottom stay; the title bar and the top border are
    // the client area now.
    RECT r{0, 0, clientW, clientH};
    AdjustWindowRectExForDpi(&r, static_cast<DWORD>(GetWindowLongW(hwnd, GWL_STYLE)), FALSE, static_cast<DWORD>(GetWindowLongW(hwnd, GWL_EXSTYLE)),
                             GetDpiForWindow(hwnd));
    return SIZE{r.right - r.left, r.bottom};
}

bool HandleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, LRESULT* result)
{
    switch (msg) {
    case WM_NCCALCSIZE: {
        if (!wp) return false;
        // Windows works out its borders; the top is then given back to the client area. A
        // maximized window hangs over the screen's edge by the border's size, at the top too.
        auto* p = reinterpret_cast<NCCALCSIZE_PARAMS*>(lp);
        const LONG top = p->rgrc[0].top;
        const LRESULT r = DefWindowProcW(hwnd, msg, wp, lp);
        if (r != 0) {
            *result = r;
            return true;
        }
        p->rgrc[0].top = top;
        if (IsZoomed(hwnd)) {
            p->rgrc[0].top += FrameY(hwnd);
            LeaveRoomForHiddenTaskbar(hwnd, p->rgrc[0]);
        }
        *result = 0;
        return true;
    }
    case WM_NCHITTEST: {
        const LRESULT def = DefWindowProcW(hwnd, msg, wp, lp);
        if (def != HTCLIENT) {
            *result = def;
            return true;
        }
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd, &pt);
        const float x = static_cast<float>(pt.x), y = static_cast<float>(pt.y);
        const int button = ButtonAt(x, y);
        if (button >= 0) {
            // Windows shows its snap layouts for a maximize button it knows of.
            *result = g.kind[button] == Action::Maximize ? HTMAXBUTTON : HTCLIENT;
            return true;
        }
        if (Resizable(hwnd) && pt.y < FrameY(hwnd)) {
            RECT rc;
            GetClientRect(hwnd, &rc);
            const int corner = FrameY(hwnd) * 2;
            *result = pt.x < corner ? HTTOPLEFT : pt.x >= rc.right - corner ? HTTOPRIGHT : HTTOP;
            return true;
        }
        *result = (y < g.strip && !g.popup) ? HTCAPTION : HTCLIENT;
        return true;
    }
    // The maximize button is Windows' own as far as the mouse goes (HTMAXBUTTON), so its click
    // arrives here and not in the client area.
    case WM_NCLBUTTONDOWN:
        if (wp != HTMAXBUTTON) return false;
        g.maxPressed = true;
        *result = 0;
        return true;
    case WM_NCLBUTTONUP:
        if (wp != HTMAXBUTTON) return false;
        if (g.maxPressed) g.maxClicked = true;
        g.maxPressed = false;
        *result = 0;
        return true;
    case WM_NCMOUSELEAVE:
        g.maxPressed = false;
        return false;
    default:
        return false;
    }
}

Action Draw(const Buttons& buttons, bool maximized, bool active)
{
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const ImGuiIO& io = ImGui::GetIO();
    const float bw = w::Px(kButtonW), bh = w::Px(kButtonH), gap = w::Px(kButtonGap);
    g.strip = w::Px(kStripH);
    g.popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    g.count = 0;
    if (buttons.minimize) g.kind[g.count++] = Action::Minimize;
    if (buttons.maximize) g.kind[g.count++] = Action::Maximize;
    g.kind[g.count++] = Action::Close;
    const float n = static_cast<float>(g.count);
    float x = std::round(vp->Size.x - w::Px(kButtonsRight) - n * bw - (n - 1.0f) * gap);
    const float y = std::round((g.strip - bh) * 0.5f);
    for (int i = 0; i < g.count; ++i) {
        g.a[i] = ImVec2(x, y);
        g.b[i] = ImVec2(x + bw, y + bh);
        x += bw + gap;
    }

    const int hot = ButtonAt(io.MousePos.x - vp->Pos.x, io.MousePos.y - vp->Pos.y);
    Action clicked = Action::None;
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) g.pressed = hot;
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        if (g.pressed >= 0 && g.pressed == hot) clicked = g.kind[hot];
        g.pressed = -1;
    }
    if (g.maxClicked) {
        g.maxClicked = false;
        clicked = Action::Maximize;
    }

    const float step = io.DeltaTime * 10.0f;
    for (int i = 0; i < g.count; ++i) {
        const bool isMax = g.kind[i] == Action::Maximize;
        const bool down = hot == i && (g.pressed == i || (isMax && g.maxPressed));
        g.hover[i] = std::clamp(g.hover[i] + (hot == i ? step : -step), 0.0f, 1.0f);
        const float t = 1.0f - std::pow(1.0f - g.hover[i], 3.0f);   // cubic out
        const ImVec2 a(vp->Pos.x + g.a[i].x, vp->Pos.y + g.a[i].y), b(vp->Pos.x + g.b[i].x, vp->Pos.y + g.b[i].y);
        const bool close = g.kind[i] == Action::Close;
        if (t > 0.0f) {
            const ImVec4 fill = close ? w::Alpha(theme::Bad(), (down ? 0.72f : 0.9f) * t) : w::Alpha(theme::Text(), (down ? 0.05f : 0.09f) * t);
            dl->AddRectFilled(a, b, ImGui::ColorConvertFloat4ToU32(fill), w::Radius());
        }
        const ImVec4 rest = active ? theme::TextMuted() : theme::TextDim();
        const ImVec4 lit = close ? ImVec4(1.0f, 1.0f, 1.0f, 1.0f) : theme::Text();
        DrawMark(dl, g.kind[i], maximized, ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), ImGui::ColorConvertFloat4ToU32(w::Mix(rest, lit, t)));
    }
    return clicked;
}

void Perform(HWND hwnd, Action action)
{
    switch (action) {
    case Action::Minimize: PostMessageW(hwnd, WM_SYSCOMMAND, SC_MINIMIZE, 0); break;
    case Action::Maximize: PostMessageW(hwnd, WM_SYSCOMMAND, IsZoomed(hwnd) ? SC_RESTORE : SC_MAXIMIZE, 0); break;
    case Action::Close: PostMessageW(hwnd, WM_CLOSE, 0, 0); break;
    default: break;
    }
}

}  // namespace paradox::ui::frame
