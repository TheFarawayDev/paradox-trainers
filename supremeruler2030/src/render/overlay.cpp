// D3D11 overlay - see overlay.h.
//
// Threading model
//  * Present / Present1 / ResizeBuffers detours run on the game's render thread.
//  * The WndProc subclass runs on the game window's thread (may or may not be the render thread).
//  * All Dear ImGui access (frame building, input feeding, backend init/teardown) is serialised by
//    g_imguiMutex. The WndProc only waits a bounded time for it, so a render thread that blocks on
//    the window thread (SendMessage inside a driver call, ...) can never deadlock with us.
//  * Shutdown may run on any other thread: it turns the detours into pass-throughs, disables the
//    hooks, waits for in-flight detour calls to drain, then tears everything down.
#include "render/overlay.h"
// ui.h before <windows.h>: rpcndr.h defines a 'small' macro that clashes with theme::Fonts::small.
#include "ui/ui.h"

#include <windows.h>
#include <malloc.h>   // _resetstkoflw
#include <d3d11.h>
#include <dxgi1_2.h>
#ifdef small
#undef small
#endif

#include <atomic>
#include <bitset>
#include <chrono>
#include <cstdio>
#include <iterator>
#include <mutex>

#include "core/core.h"
#include "imgui.h"
#include "imgui_internal.h"   // ErrorRecoveryStoreState / ErrorRecoveryTryToRecoverState
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace sc::overlay {
namespace {

constexpr const char* kCh = "overlay";
constexpr const char* kHookPresent = "overlay.present";
constexpr const char* kHookPresent1 = "overlay.present1";
constexpr const char* kHookResize = "overlay.resize_buffers";
constexpr const char* kCfgToggleKey = "ui.toggle_key";

constexpr int kVtPresent = 8;         // IDXGISwapChain::Present
constexpr int kVtResizeBuffers = 13;  // IDXGISwapChain::ResizeBuffers
constexpr int kVtPresent1 = 22;       // IDXGISwapChain1::Present1

constexpr int kMaxInitAttempts = 5;
constexpr int kMaxFrameFaults = 3;    // consecutive faults before the UI frame callback is disabled
constexpr int kMaxPumpFaults = 8;     // total faults before the game-thread pump is disabled

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using Present1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
using ResizeBuffersFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);

// ------------------------------------------------------------------ state
// Hook trampolines (written once by hooks::Create before the hook is enabled).
PresentFn g_origPresent = nullptr;
Present1Fn g_origPresent1 = nullptr;
ResizeBuffersFn g_origResize = nullptr;
bool g_hooksCreated = false;      // all mandatory hooks exist (vtable read + Present + ResizeBuffers)
bool g_presentCreated = false;    // per-hook flags so a partially failed Init can be retried
bool g_resizeCreated = false;
bool g_present1Tried = false;
bool g_present1Hooked = false;
bool g_stateLeaked = false;       // a Shutdown skipped ImGui teardown; re-Init would race the stuck render thread

std::mutex g_lifecycleMutex;   // Init / Shutdown
std::atomic<bool> g_active{false};        // Init succeeded and Shutdown not yet run
std::atomic<bool> g_shuttingDown{false};  // detours become pass-through
std::atomic<int> g_presentInFlight{0};
std::atomic<int> g_wndInFlight{0};

std::recursive_timed_mutex g_imguiMutex;  // guards everything below that touches ImGui / D3D objects
std::atomic<bool> g_ready{false};
std::atomic<bool> g_initFailed{false};
int g_initAttempts = 0;
bool g_uiInitDone = false;
IDXGISwapChain* g_swapchain = nullptr;    // identity only, no reference held
std::atomic<HWND> g_hwnd{nullptr};
std::atomic<ID3D11Device*> g_device{nullptr};          // referenced
std::atomic<ID3D11DeviceContext*> g_context{nullptr};  // referenced

std::atomic<FrameFn> g_onFrame{nullptr};
std::atomic<PumpFn> g_pump{nullptr};
int g_frameFaults = 0;
std::atomic<int> g_pumpFaults{0};

std::atomic<bool> g_menuVisible{false};
std::atomic<int> g_toggleKey{VK_INSERT};
std::atomic<float> g_dpiScale{1.0f};
std::atomic<uint64_t> g_frameCount{0};

// WndProc subclass
std::atomic<WNDPROC> g_origWndProc{nullptr};
HWND g_subclassedHwnd = nullptr;
UINT g_cursorMsg = 0;   // private registered message: "re-sync cursor visibility on the window thread"

// Cursor visibility (window thread only, except the atomic flag read by Shutdown)
std::atomic<bool> g_cursorForced{false};
int g_cursorShowCalls = 0;

// Input routing bookkeeping (window thread only)
std::bitset<256> g_keySwallowed;      // key-downs we hid from the game -> hide their key-up too
uint32_t g_mouseSwallowed = 0;        // same for mouse buttons (bit per button 0..4)
uint32_t g_imguiButtons = 0;          // mouse buttons whose down ImGui has seen
bool g_eatNextChar = false;           // swallow the WM_CHAR produced by a character toggle key

thread_local bool t_inPresent = false;

// ------------------------------------------------------------------ small helpers
struct InFlight {
    std::atomic<int>& c;
    explicit InFlight(std::atomic<int>& counter) : c(counter) { c.fetch_add(1, std::memory_order_acq_rel); }
    ~InFlight() { c.fetch_sub(1, std::memory_order_acq_rel); }
    InFlight(const InFlight&) = delete;
    InFlight& operator=(const InFlight&) = delete;
};

template <class T> void SafeRelease(T*& p) {
    if (p) { p->Release(); p = nullptr; }
}

bool WaitForZero(const std::atomic<int>& c, DWORD timeoutMs) {
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    while (c.load(std::memory_order_acquire) != 0) {
        if (GetTickCount64() >= deadline) return false;
        Sleep(1);
    }
    return true;
}

// SEH guard for callbacks owned by other modules: a fault in them must not take the game down.
// Kept free of C++ objects with destructors (required for __try).
int FaultFilter(unsigned long code, unsigned long* out) {
    *out = code;
    return EXCEPTION_EXECUTE_HANDLER;
}
bool GuardedCall(void (*fn)(), unsigned long* faultCode) {
    __try {
        fn();
        return true;
    } __except (FaultFilter(GetExceptionCode(), faultCode)) {
        // Re-arm the guard page, otherwise the next overflow on this thread kills the process.
        if (*faultCode == EXCEPTION_STACK_OVERFLOW) _resetstkoflw();
        return false;
    }
}

float DpiScaleFor(HWND hwnd) {
    const UINT dpi = hwnd ? GetDpiForWindow(hwnd) : 0;
    return dpi ? static_cast<float>(dpi) / 96.0f : 1.0f;
}

DXGI_FORMAT ViewFormatFor(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:    return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:    return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_B8G8R8X8_TYPELESS:    return DXGI_FORMAT_B8G8R8X8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default:                               return f;
    }
}

// Render target view for the swapchain's current back buffer. Created per frame and released right
// after drawing, so we never hold a back-buffer reference that would block ResizeBuffers or keep a
// swapchain alive after the game releases it (flip-model allows only one swapchain per HWND).
ID3D11RenderTargetView* CreateBackBufferRtv(IDXGISwapChain* sc, ID3D11Device* dev) {
    ID3D11Texture2D* bb = nullptr;
    HRESULT hr = sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb));
    if (FAILED(hr) || !bb) return nullptr;
    D3D11_TEXTURE2D_DESC td{};
    bb->GetDesc(&td);
    D3D11_RENDER_TARGET_VIEW_DESC rd{};
    rd.Format = ViewFormatFor(td.Format);
    rd.ViewDimension = td.SampleDesc.Count > 1 ? D3D11_RTV_DIMENSION_TEXTURE2DMS : D3D11_RTV_DIMENSION_TEXTURE2D;
    ID3D11RenderTargetView* rtv = nullptr;
    hr = dev->CreateRenderTargetView(bb, &rd, &rtv);
    bb->Release();
    if (FAILED(hr)) {
        static bool logged = false;
        if (!logged) {
            logged = true;
            SC_ERROR(kCh, "CreateRenderTargetView failed (hr=0x%08X, format=%d)", static_cast<unsigned>(hr), static_cast<int>(td.Format));
        }
        return nullptr;
    }
    return rtv;
}

// ------------------------------------------------------------------ vtable discovery
LRESULT CALLBACK DummyWndProc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcW(h, m, w, l); }

struct SwapChainVtable {
    uintptr_t present = 0, resizeBuffers = 0, present1 = 0;
};

bool ReadSwapChainVtable(SwapChainVtable& out) {
    const HINSTANCE inst = GetModuleHandleW(nullptr);
    wchar_t className[64];
    swprintf_s(className, L"ParadoxDummy_%lu_%llu", GetCurrentProcessId(), static_cast<unsigned long long>(GetTickCount64()));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &DummyWndProc;
    wc.hInstance = inst;
    wc.lpszClassName = className;
    if (!RegisterClassExW(&wc)) {
        SC_ERROR(kCh, "RegisterClassExW failed (err=%lu)", GetLastError());
        return false;
    }
    HWND hwnd = CreateWindowExW(0, className, L"", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr, inst, nullptr);
    if (!hwnd) {
        SC_ERROR(kCh, "CreateWindowExW (dummy) failed (err=%lu)", GetLastError());
        UnregisterClassW(className, inst);
        return false;
    }

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 1;
    sd.BufferDesc.Width = 64;
    sd.BufferDesc.Height = 64;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    IDXGISwapChain* sc = nullptr;
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    HRESULT hr = E_FAIL;
    for (D3D_DRIVER_TYPE type : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
        hr = D3D11CreateDeviceAndSwapChain(nullptr, type, nullptr, 0, levels, static_cast<UINT>(std::size(levels)),
                                           D3D11_SDK_VERSION, &sd, &sc, &dev, nullptr, &ctx);
        if (SUCCEEDED(hr)) break;
        SC_WARN(kCh, "dummy D3D11CreateDeviceAndSwapChain (%s) failed (hr=0x%08X)",
                type == D3D_DRIVER_TYPE_HARDWARE ? "hardware" : "warp", static_cast<unsigned>(hr));
    }

    bool ok = false;
    if (SUCCEEDED(hr) && sc) {
        void** vt = *reinterpret_cast<void***>(sc);
        out.present = reinterpret_cast<uintptr_t>(vt[kVtPresent]);
        out.resizeBuffers = reinterpret_cast<uintptr_t>(vt[kVtResizeBuffers]);
        IDXGISwapChain1* sc1 = nullptr;
        if (SUCCEEDED(sc->QueryInterface(__uuidof(IDXGISwapChain1), reinterpret_cast<void**>(&sc1))) && sc1) {
            out.present1 = reinterpret_cast<uintptr_t>((*reinterpret_cast<void***>(sc1))[kVtPresent1]);
            sc1->Release();
        }
        ok = out.present && out.resizeBuffers;
    }
    SafeRelease(sc);
    SafeRelease(ctx);
    SafeRelease(dev);
    DestroyWindow(hwnd);
    UnregisterClassW(className, inst);
    return ok;
}

// ------------------------------------------------------------------ cursor (window thread only)
void SyncCursor() {
    const bool want = g_menuVisible.load(std::memory_order_acquire) && !g_shuttingDown.load(std::memory_order_acquire);
    const bool forced = g_cursorForced.load(std::memory_order_acquire);
    if (want && !forced) {
        // The display counter is per thread; raise it until the cursor is visible and remember how
        // many increments we made so hiding the menu restores the game's exact state.
        int calls = 0;
        int count = -1;
        while (count < 0 && calls < 64) {
            count = ShowCursor(TRUE);
            ++calls;
        }
        g_cursorShowCalls = calls;
        g_cursorForced.store(true, std::memory_order_release);
    } else if (!want && forced) {
        for (int i = 0; i < g_cursorShowCalls; ++i) ShowCursor(FALSE);
        g_cursorShowCalls = 0;
        g_cursorForced.store(false, std::memory_order_release);
    }
}

void RequestCursorSync() {
    const HWND hwnd = g_hwnd.load(std::memory_order_acquire);
    if (hwnd && g_cursorMsg && g_origWndProc.load(std::memory_order_acquire)) PostMessageW(hwnd, g_cursorMsg, 0, 0);
}

// ------------------------------------------------------------------ WndProc
bool IsMouseMsg(UINT m) { return m >= WM_MOUSEFIRST && m <= WM_MOUSELAST; }

bool IsKeyMsg(UINT m) {
    switch (m) {
    case WM_KEYDOWN: case WM_KEYUP: case WM_SYSKEYDOWN: case WM_SYSKEYUP:
    case WM_CHAR: case WM_SYSCHAR: case WM_DEADCHAR: case WM_SYSDEADCHAR: case WM_UNICHAR:
        return true;
    default:
        return false;
    }
}

// Returns button index 0..4 and whether this is a down (else up); -1 when not a button message.
int MouseButtonOf(UINT m, WPARAM wp, bool* down) {
    switch (m) {
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: *down = true;  return 0;
    case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: *down = true;  return 1;
    case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: *down = true;  return 2;
    case WM_XBUTTONDOWN: case WM_XBUTTONDBLCLK: *down = true;  return GET_XBUTTON_WPARAM(wp) == XBUTTON1 ? 3 : 4;
    case WM_LBUTTONUP: *down = false; return 0;
    case WM_RBUTTONUP: *down = false; return 1;
    case WM_MBUTTONUP: *down = false; return 2;
    case WM_XBUTTONUP: *down = false; return GET_XBUTTON_WPARAM(wp) == XBUTTON1 ? 3 : 4;
    default: return -1;
    }
}

// Messages ImGui still receives while the menu is hidden: hover tracking for the status pill,
// releases of buttons ImGui saw go down, and focus changes (so ImGui never keeps stuck input).
bool FeedWhenHidden(UINT m) {
    switch (m) {
    case WM_MOUSEMOVE: case WM_NCMOUSEMOVE: case WM_MOUSELEAVE: case WM_NCMOUSELEAVE:
    case WM_KEYUP: case WM_SYSKEYUP:
    case WM_SETFOCUS: case WM_KILLFOCUS: case WM_ACTIVATEAPP: case WM_INPUTLANGCHANGE: case WM_DEVICECHANGE:
        return true;
    default:
        return false;
    }
}

struct ImGuiFlags {
    bool valid = false, handled = false;
    bool wantMouse = false, wantKeyboard = false, wantText = false;
};

ImGuiFlags FeedImGui(HWND h, UINT msg, WPARAM wp, LPARAM lp, bool visible) {
    ImGuiFlags f;
    std::unique_lock<std::recursive_timed_mutex> lk(g_imguiMutex, std::defer_lock);
    if (!lk.try_lock_for(std::chrono::milliseconds(50))) return f;
    if (!g_ready.load(std::memory_order_acquire) || !ImGui::GetCurrentContext()) return f;

    bool down = false;
    const int btn = MouseButtonOf(msg, wp, &down);
    bool feed = visible || FeedWhenHidden(msg);
    if (btn >= 0) {
        // Buttons: ImGui sees downs only while visible, and ups only for downs it saw.
        if (down) feed = visible;
        else feed = (g_imguiButtons & (1u << btn)) != 0;
        if (feed) {
            if (down) g_imguiButtons |= 1u << btn;
            else g_imguiButtons &= ~(1u << btn);
        }
    }
    if (msg == WM_KILLFOCUS) g_imguiButtons = 0;
    if (feed) f.handled = ImGui_ImplWin32_WndProcHandler(h, msg, wp, lp) != 0;

    const ImGuiIO& io = ImGui::GetIO();
    f.valid = true;
    f.wantMouse = io.WantCaptureMouse;
    f.wantKeyboard = io.WantCaptureKeyboard;
    f.wantText = io.WantTextInput;
    return f;
}

LRESULT PassOn(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    const WNDPROC orig = g_origWndProc.load(std::memory_order_acquire);
    return orig ? CallWindowProcW(orig, h, msg, wp, lp) : DefWindowProcW(h, msg, wp, lp);
}

LRESULT CALLBACK HkWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    InFlight guard(g_wndInFlight);

    if (g_cursorMsg && msg == g_cursorMsg) {
        SyncCursor();
        return 0;
    }
    SyncCursor();   // cheap: only acts on visibility transitions

    if (g_shuttingDown.load(std::memory_order_acquire) || !g_ready.load(std::memory_order_acquire)) return PassOn(h, msg, wp, lp);

    if (msg == WM_DPICHANGED) g_dpiScale.store(static_cast<float>(HIWORD(wp)) / 96.0f, std::memory_order_release);

    const bool visible = g_menuVisible.load(std::memory_order_acquire);

    // Toggle key. Ignored while typing into a text field if the key would produce a character.
    if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && static_cast<int>(wp) == g_toggleKey.load(std::memory_order_relaxed)) {
        const int vk = static_cast<int>(wp) & 0xFF;
        const bool producesChar = MapVirtualKeyW(static_cast<UINT>(vk), MAPVK_VK_TO_CHAR) != 0;
        bool typing = false;
        if (visible && producesChar) {
            const ImGuiFlags probe = FeedImGui(h, WM_NULL, 0, 0, false);
            typing = probe.valid && probe.wantText;
        }
        if (!typing) {
            g_keySwallowed.set(static_cast<size_t>(vk));
            if (lp & (1 << 30)) return 0;   // autorepeat
            g_menuVisible.store(!visible, std::memory_order_release);
            g_eatNextChar = producesChar;
            SyncCursor();
            return 0;
        }
    }

    const ImGuiFlags f = FeedImGui(h, msg, wp, lp, visible);
    const bool wantMouse = visible && f.valid && f.wantMouse;
    const bool wantKeyboard = visible && f.valid && (f.wantKeyboard || f.wantText);

    // Mouse
    if (IsMouseMsg(msg)) {
        bool down = false;
        const int btn = MouseButtonOf(msg, wp, &down);
        if (btn >= 0 && !down) {
            const uint32_t bit = 1u << btn;
            if (g_mouseSwallowed & bit) { g_mouseSwallowed &= ~bit; return 0; }
            return PassOn(h, msg, wp, lp);
        }
        if (wantMouse) {
            if (btn >= 0) g_mouseSwallowed |= 1u << btn;
            return 0;
        }
        return PassOn(h, msg, wp, lp);
    }

    if (msg == WM_SETCURSOR && visible && LOWORD(lp) == HTCLIENT) {
        if (wantMouse && f.handled) return TRUE;
        const LRESULT r = PassOn(h, msg, wp, lp);
        if (!GetCursor()) SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW)));   // game hides its cursor; keep one while the menu is up
        return r;
    }

    // Keyboard
    if (IsKeyMsg(msg)) {
        switch (msg) {
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            const size_t vk = static_cast<size_t>(wp & 0xFF);
            const bool altF4 = msg == WM_SYSKEYDOWN && wp == VK_F4;
            if (wantKeyboard && !altF4) { g_keySwallowed.set(vk); return 0; }
            return PassOn(h, msg, wp, lp);
        }
        case WM_KEYUP:
        case WM_SYSKEYUP: {
            const size_t vk = static_cast<size_t>(wp & 0xFF);
            if (g_keySwallowed.test(vk)) { g_keySwallowed.reset(vk); return 0; }
            return PassOn(h, msg, wp, lp);
        }
        case WM_UNICHAR:
            if (wp == UNICODE_NOCHAR) return PassOn(h, msg, wp, lp);
            [[fallthrough]];
        default:   // character messages
            if (g_eatNextChar && (msg == WM_CHAR || msg == WM_SYSCHAR)) { g_eatNextChar = false; return 0; }
            if (wantKeyboard) return 0;
            return PassOn(h, msg, wp, lp);
        }
    }

    // Raw input: hide only the device class ImGui is capturing; DefWindowProc still cleans up.
    if (msg == WM_INPUT && visible && (wantMouse || wantKeyboard)) {
        RAWINPUTHEADER hdr{};
        UINT size = sizeof(hdr);
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_HEADER, &hdr, &size, sizeof(RAWINPUTHEADER)) == sizeof(hdr)) {
            if ((hdr.dwType == RIM_TYPEMOUSE && wantMouse) || (hdr.dwType == RIM_TYPEKEYBOARD && wantKeyboard))
                return DefWindowProcW(h, msg, wp, lp);
        }
    }

    if (msg == WM_KILLFOCUS || (msg == WM_ACTIVATEAPP && !wp)) {
        // The matching key/button-ups go to whichever window has focus now (Alt+Tab sends Alt-up
        // elsewhere). Forget what we swallowed so a later up for the same key reaches the game.
        g_eatNextChar = false;
        g_keySwallowed.reset();
        g_mouseSwallowed = 0;
    }
    return PassOn(h, msg, wp, lp);
}

bool SubclassWindow(HWND hwnd) {
    // Publish the current proc before swapping so a message arriving mid-swap can be forwarded.
    const auto cur = reinterpret_cast<WNDPROC>(GetWindowLongPtrW(hwnd, GWLP_WNDPROC));
    if (!cur) {
        SC_ERROR(kCh, "GetWindowLongPtrW(GWLP_WNDPROC) failed (err=%lu); input routing disabled", GetLastError());
        return false;
    }
    g_origWndProc.store(cur, std::memory_order_release);
    SetLastError(0);
    const auto prev = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&HkWndProc)));
    if (!prev && GetLastError() != 0) {
        SC_ERROR(kCh, "SetWindowLongPtrW(GWLP_WNDPROC) failed (err=%lu); input routing disabled", GetLastError());
        g_origWndProc.store(nullptr, std::memory_order_release);
        return false;
    }
    if (prev && prev != cur) g_origWndProc.store(prev, std::memory_order_release);
    g_subclassedHwnd = hwnd;
    return true;
}

void UnsubclassWindow() {
    const HWND hwnd = g_subclassedHwnd;
    const WNDPROC orig = g_origWndProc.load(std::memory_order_acquire);
    if (!hwnd || !orig) return;
    if (IsWindow(hwnd)) {
        const auto cur = reinterpret_cast<WNDPROC>(GetWindowLongPtrW(hwnd, GWLP_WNDPROC));
        if (cur != &HkWndProc)
            SC_WARN(kCh, "another WndProc subclass sits on top of ours; restoring the original anyway");
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(orig));
    }
    g_subclassedHwnd = nullptr;
    // g_origWndProc stays valid: a HkWndProc call already in flight still forwards through it.
}

// ------------------------------------------------------------------ ImGui lifetime (g_imguiMutex held)
void ReleaseDevice() {
    ID3D11DeviceContext* ctx = g_context.exchange(nullptr);
    ID3D11Device* dev = g_device.exchange(nullptr);
    SafeRelease(ctx);
    SafeRelease(dev);
}

bool InitImGui(IDXGISwapChain* sc) {
    DXGI_SWAP_CHAIN_DESC desc{};
    HRESULT hr = sc->GetDesc(&desc);
    if (FAILED(hr) || !desc.OutputWindow || !IsWindow(desc.OutputWindow)) {
        SC_WARN(kCh, "swapchain has no usable output window yet (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }
    ID3D11Device* dev = nullptr;
    hr = sc->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&dev));
    if (FAILED(hr) || !dev) {
        SC_ERROR(kCh, "swapchain is not backed by a D3D11 device (hr=0x%08X)", static_cast<unsigned>(hr));
        g_initFailed.store(true);
        return false;
    }
    ID3D11DeviceContext* ctx = nullptr;
    dev->GetImmediateContext(&ctx);

    const HWND hwnd = desc.OutputWindow;
    g_dpiScale.store(DpiScaleFor(hwnd), std::memory_order_release);

    IMGUI_CHECKVERSION();
    // CreateContext keeps a previously current context current; make sure ours is the one in use.
    ImGui::SetCurrentContext(ImGui::CreateContext());
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;   // layout is persisted by the UI module
    io.LogFilename = nullptr;
    io.MouseDrawCursor = false; // always use the OS cursor

    if (!ImGui_ImplWin32_Init(hwnd)) {
        SC_ERROR(kCh, "ImGui_ImplWin32_Init failed");
        ImGui::DestroyContext();
        SafeRelease(ctx);
        SafeRelease(dev);
        return false;
    }
    if (!ImGui_ImplDX11_Init(dev, ctx)) {
        SC_ERROR(kCh, "ImGui_ImplDX11_Init failed");
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        SafeRelease(ctx);
        SafeRelease(dev);
        return false;
    }

    g_device.store(dev, std::memory_order_release);
    g_context.store(ctx, std::memory_order_release);
    g_hwnd.store(hwnd, std::memory_order_release);
    g_swapchain = sc;

    if (!g_uiInitDone) {
        g_uiInitDone = true;
        sc::ui::Init();
    }

    SubclassWindow(hwnd);
    g_ready.store(true, std::memory_order_release);

    SC_INFO(kCh, "ready: hwnd=%p %ux%u fmt=%d feature_level=0x%X dpi_scale=%.2f",
            static_cast<void*>(hwnd), desc.BufferDesc.Width, desc.BufferDesc.Height,
            static_cast<int>(desc.BufferDesc.Format), static_cast<unsigned>(dev->GetFeatureLevel()),
            static_cast<double>(g_dpiScale.load()));
    return true;
}

// Backend shutdown functions dereference their data unconditionally, so check it first.
void ShutdownRendererBackend() {
    if (ImGui::GetCurrentContext() && ImGui::GetIO().BackendRendererUserData) ImGui_ImplDX11_Shutdown();
}
void ShutdownPlatformBackend() {
    if (ImGui::GetCurrentContext() && ImGui::GetIO().BackendPlatformUserData) ImGui_ImplWin32_Shutdown();
}

void DestroyImGui() {
    if (ImGui::GetCurrentContext()) {
        ShutdownRendererBackend();
        ShutdownPlatformBackend();
        ImGui::DestroyContext();
    }
    ReleaseDevice();
}

// Follow the game onto a new swapchain (fullscreen toggle, device reset, window recreation).
// Returns true if 'sc' is the swapchain we draw on.
bool AdoptSwapchain(IDXGISwapChain* sc) {
    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(sc->GetDesc(&desc))) return false;
    const HWND ourHwnd = g_hwnd.load(std::memory_order_acquire);
    if (desc.OutputWindow != ourHwnd) {
        if (IsWindow(ourHwnd) || !desc.OutputWindow || !IsWindow(desc.OutputWindow)) return false;   // a foreign window
        // Our window is gone: the game recreated it.
        SC_INFO(kCh, "game window changed from %p to %p; rebinding", static_cast<void*>(ourHwnd), static_cast<void*>(desc.OutputWindow));
        UnsubclassWindow();
        ShutdownPlatformBackend();
        if (!ImGui_ImplWin32_Init(desc.OutputWindow)) {
            SC_ERROR(kCh, "ImGui_ImplWin32_Init failed on rebind; overlay disabled");
            g_ready.store(false, std::memory_order_release);
            g_initFailed.store(true);
            return false;
        }
        g_hwnd.store(desc.OutputWindow, std::memory_order_release);
        g_dpiScale.store(DpiScaleFor(desc.OutputWindow), std::memory_order_release);
        SubclassWindow(desc.OutputWindow);
    }

    ID3D11Device* dev = nullptr;
    if (FAILED(sc->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&dev))) || !dev) return false;
    if (dev != g_device.load(std::memory_order_acquire)) {
        SC_INFO(kCh, "game switched D3D11 device; rebinding renderer");
        ID3D11DeviceContext* ctx = nullptr;
        dev->GetImmediateContext(&ctx);
        ShutdownRendererBackend();
        ReleaseDevice();
        if (!ImGui_ImplDX11_Init(dev, ctx)) {
            SC_ERROR(kCh, "ImGui_ImplDX11_Init failed on rebind; overlay disabled");
            SafeRelease(ctx);
            SafeRelease(dev);
            g_ready.store(false, std::memory_order_release);
            g_initFailed.store(true);
            return false;
        }
        g_device.store(dev, std::memory_order_release);
        g_context.store(ctx, std::memory_order_release);
    } else {
        dev->Release();
    }
    g_swapchain = sc;
    return true;
}

// Returns true if this Present is for the swapchain we draw on.
bool PrepareSwapchain(IDXGISwapChain* sc) {
    if (g_initFailed.load(std::memory_order_acquire)) return false;
    if (!g_ready.load(std::memory_order_acquire)) {
        if (InitImGui(sc)) return true;
        if (++g_initAttempts >= kMaxInitAttempts && !g_initFailed.exchange(true))
            SC_ERROR(kCh, "overlay initialisation failed %d times; giving up", g_initAttempts);
        return false;
    }
    // Always re-validate, even when sc == g_swapchain: a swapchain recreated together with a new
    // device can land at the old address, and drawing with the stale device would fail every frame.
    // GetDesc + GetDevice per frame is negligible.
    return AdoptSwapchain(sc);
}

void RunFrameCallback() {
    const FrameFn fn = g_onFrame.load(std::memory_order_acquire);
    if (!fn) return;
    ImGuiErrorRecoveryState state;
    ImGui::ErrorRecoveryStoreState(&state);
    unsigned long code = 0;
    if (GuardedCall(fn, &code)) {
        g_frameFaults = 0;
        return;
    }
    // Close windows/stacks the faulting UI left open. Each recovered item is reported through
    // IM_ASSERT when ConfigErrorRecoveryEnableAssert is set (the default), which aborts debug builds.
    ImGuiIO& io = ImGui::GetIO();
    const bool assertOn = io.ConfigErrorRecoveryEnableAssert;
    io.ConfigErrorRecoveryEnableAssert = false;
    ImGui::ErrorRecoveryTryToRecoverState(&state);
    io.ConfigErrorRecoveryEnableAssert = assertOn;
    ++g_frameFaults;
    SC_ERROR(kCh, "UI frame faulted (exception 0x%08lX), %d in a row", code, g_frameFaults);
    if (g_frameFaults >= kMaxFrameFaults) {
        g_onFrame.store(nullptr, std::memory_order_release);
        SC_ERROR(kCh, "UI frame disabled after repeated faults; see log above");
    }
}

// Hull/domain/compute shader bindings (with class instances), saved and restored around ImGui.
struct ShaderStageBackup {
    static constexpr UINT kMaxInstances = 256;   // D3D11 limit per stage
    ID3D11HullShader* hs = nullptr;
    ID3D11DomainShader* ds = nullptr;
    ID3D11ComputeShader* cs = nullptr;
    ID3D11ClassInstance* hsInst[kMaxInstances] = {};
    ID3D11ClassInstance* dsInst[kMaxInstances] = {};
    ID3D11ClassInstance* csInst[kMaxInstances] = {};
    UINT hsCount = kMaxInstances, dsCount = kMaxInstances, csCount = kMaxInstances;

    void Save(ID3D11DeviceContext* c) {
        c->HSGetShader(&hs, hsInst, &hsCount);
        c->DSGetShader(&ds, dsInst, &dsCount);
        c->CSGetShader(&cs, csInst, &csCount);
    }
    void Restore(ID3D11DeviceContext* c) {
        c->HSSetShader(hs, hsInst, hsCount);
        c->DSSetShader(ds, dsInst, dsCount);
        c->CSSetShader(cs, csInst, csCount);
        SafeRelease(hs);
        SafeRelease(ds);
        SafeRelease(cs);
        for (UINT i = 0; i < hsCount; ++i) SafeRelease(hsInst[i]);
        for (UINT i = 0; i < dsCount; ++i) SafeRelease(dsInst[i]);
        for (UINT i = 0; i < csCount; ++i) SafeRelease(csInst[i]);
    }
};

void RenderFrame(IDXGISwapChain* sc) {
    ID3D11Device* dev = g_device.load(std::memory_order_acquire);
    ID3D11DeviceContext* ctx = g_context.load(std::memory_order_acquire);
    if (!dev || !ctx) return;

    // While the menu is hidden ImGui must not touch the OS cursor: the Win32 backend calls
    // SetCursor whenever its cursor shape changes (e.g. leaving the status pill), which would
    // override the game's own cursor.
    ImGuiIO& io = ImGui::GetIO();
    if (g_menuVisible.load(std::memory_order_acquire)) io.ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
    else io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    RunFrameCallback();
    ImGui::Render();

    ID3D11RenderTargetView* rtv = CreateBackBufferRtv(sc, dev);
    if (rtv) {
        ID3D11RenderTargetView* prevRtv[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
        ID3D11DepthStencilView* prevDsv = nullptr;
        ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, prevRtv, &prevDsv);
        // The DX11 backend nulls HS/DS/CS without restoring them; keep the game's bindings intact.
        ShaderStageBackup stages;
        stages.Save(ctx);
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, prevRtv, prevDsv);
        stages.Restore(ctx);
        for (auto*& p : prevRtv) SafeRelease(p);
        SafeRelease(prevDsv);
        rtv->Release();
    }
    g_frameCount.fetch_add(1, std::memory_order_relaxed);
}

void CallPump() {
    const PumpFn fn = g_pump.load(std::memory_order_acquire);
    if (!fn) return;
    unsigned long code = 0;
    if (GuardedCall(fn, &code)) return;
    const int faults = g_pumpFaults.fetch_add(1) + 1;
    SC_ERROR(kCh, "game-thread pump faulted (exception 0x%08lX), %d total", code, faults);
    PumpFn expected = fn;
    if (faults >= kMaxPumpFaults && g_pump.compare_exchange_strong(expected, nullptr)) {
        SC_ERROR(kCh, "game-thread pump disabled after repeated faults");
        if (g_ready.load(std::memory_order_acquire))
            sc::ui::Toast(sc::ui::ToastKind::Error, "Sync pump crashed repeatedly and was disabled. Check the log.");
    }
}

void OnPresent(IDXGISwapChain* sc, UINT flags) {
    if (flags & DXGI_PRESENT_TEST) return;   // occlusion probe, nothing is shown

    bool primary = false;
    {
        std::unique_lock<std::recursive_timed_mutex> lk(g_imguiMutex);
        primary = PrepareSwapchain(sc);
    }
    if (!primary && g_ready.load(std::memory_order_acquire)) return;   // foreign swapchain

    CallPump();   // runs before the UI frame, also when the overlay itself could not initialise
    if (!primary) return;

    std::unique_lock<std::recursive_timed_mutex> lk(g_imguiMutex);
    if (g_ready.load(std::memory_order_acquire) && !g_shuttingDown.load(std::memory_order_acquire)) RenderFrame(sc);
}

// ------------------------------------------------------------------ detours
// t_inPresent stays set across the original call so Present -> Present1 (or a nested hooked
// overlay) never renders twice per frame.
HRESULT STDMETHODCALLTYPE HkPresent(IDXGISwapChain* sc, UINT syncInterval, UINT flags) {
    InFlight guard(g_presentInFlight);
    const bool outer = !t_inPresent;
    if (outer) {
        t_inPresent = true;
        if (!g_shuttingDown.load(std::memory_order_acquire)) OnPresent(sc, flags);
    }
    const HRESULT hr = g_origPresent(sc, syncInterval, flags);
    if (outer) t_inPresent = false;
    return hr;
}

HRESULT STDMETHODCALLTYPE HkPresent1(IDXGISwapChain1* sc, UINT syncInterval, UINT flags, const DXGI_PRESENT_PARAMETERS* params) {
    InFlight guard(g_presentInFlight);
    const bool outer = !t_inPresent;
    if (outer) {
        t_inPresent = true;
        if (!g_shuttingDown.load(std::memory_order_acquire)) OnPresent(sc, flags);
    }
    const HRESULT hr = g_origPresent1(sc, syncInterval, flags, params);
    if (outer) t_inPresent = false;
    return hr;
}

HRESULT STDMETHODCALLTYPE HkResizeBuffers(IDXGISwapChain* sc, UINT count, UINT w, UINT h, DXGI_FORMAT fmt, UINT flags) {
    InFlight guard(g_presentInFlight);
    bool ours = false;
    if (!g_shuttingDown.load(std::memory_order_acquire)) {
        // No back-buffer reference is held between frames (RTV is per frame), so only the backend's
        // device objects are dropped here; ImGui_ImplDX11_NewFrame recreates them lazily.
        std::unique_lock<std::recursive_timed_mutex> lk(g_imguiMutex);
        ours = g_ready.load(std::memory_order_acquire) && sc == g_swapchain;
        if (ours) ImGui_ImplDX11_InvalidateDeviceObjects();
    }
    // The lock is not held across the original: it may send messages to the window thread.
    const HRESULT hr = g_origResize(sc, count, w, h, fmt, flags);
    if (FAILED(hr)) SC_WARN(kCh, "ResizeBuffers(%u x %u) failed (hr=0x%08X)", w, h, static_cast<unsigned>(hr));
    else if (ours) SC_DEBUG(kCh, "ResizeBuffers %u x %u", w, h);
    return hr;
}

bool InstallHooks() {
    if (!g_hooksCreated) {
        SwapChainVtable vt;
        if (!ReadSwapChainVtable(vt)) {
            SC_ERROR(kCh, "could not read the IDXGISwapChain vtable");
            return false;
        }
        // Each hook is created at most once (hooks::Create rejects duplicate names), so a retry after
        // a partial failure picks up where the last attempt stopped.
        if (!g_presentCreated) {
            if (!hooks::Create(kHookPresent, vt.present, reinterpret_cast<void*>(&HkPresent), reinterpret_cast<void**>(&g_origPresent))) {
                SC_ERROR(kCh, "hook Present (%p) failed", reinterpret_cast<void*>(vt.present));
                return false;
            }
            g_presentCreated = true;
        }
        if (!g_resizeCreated) {
            if (!hooks::Create(kHookResize, vt.resizeBuffers, reinterpret_cast<void*>(&HkResizeBuffers), reinterpret_cast<void**>(&g_origResize))) {
                SC_ERROR(kCh, "hook ResizeBuffers (%p) failed", reinterpret_cast<void*>(vt.resizeBuffers));
                return false;
            }
            g_resizeCreated = true;
        }
        if (!g_present1Tried && vt.present1 && vt.present1 != vt.present) {
            g_present1Tried = true;
            g_present1Hooked = hooks::Create(kHookPresent1, vt.present1, reinterpret_cast<void*>(&HkPresent1),
                                             reinterpret_cast<void**>(&g_origPresent1));
            if (!g_present1Hooked) SC_WARN(kCh, "hook Present1 failed; continuing with Present only");
        }
        g_hooksCreated = true;
        SC_INFO(kCh, "swapchain vtable: Present=%p ResizeBuffers=%p Present1=%p",
                reinterpret_cast<void*>(vt.present), reinterpret_cast<void*>(vt.resizeBuffers), reinterpret_cast<void*>(vt.present1));
    }
    // Resize first so it is live before the first frame we draw.
    if (!hooks::Enable(kHookResize, true) || !hooks::Enable(kHookPresent, true)) {
        SC_ERROR(kCh, "enabling swapchain hooks failed");
        hooks::Enable(kHookPresent, false);
        hooks::Enable(kHookResize, false);
        return false;
    }
    if (g_present1Hooked && !hooks::Enable(kHookPresent1, true)) SC_WARN(kCh, "enabling Present1 hook failed");
    return true;
}

void DisableHooks() {
    if (g_presentCreated) hooks::Enable(kHookPresent, false);
    if (g_present1Hooked) hooks::Enable(kHookPresent1, false);
    if (g_resizeCreated) hooks::Enable(kHookResize, false);
}

} // namespace

// ------------------------------------------------------------------ public API
bool Init(FrameFn onFrame) {
    std::lock_guard<std::mutex> lifecycle(g_lifecycleMutex);
    if (g_active.load()) return true;
    if (g_stateLeaked) {
        SC_ERROR(kCh, "Init refused: a previous Shutdown could not tear down the overlay (render thread stuck)");
        return false;
    }

    g_onFrame.store(onFrame, std::memory_order_release);
    int vk = cfg::GetInt(kCfgToggleKey, VK_INSERT);
    if (vk <= 0 || vk > 0xFE) vk = VK_INSERT;
    g_toggleKey.store(vk);
    if (!g_cursorMsg) g_cursorMsg = RegisterWindowMessageW(L"Paradox.Overlay.SyncCursor");

    g_shuttingDown.store(false);
    g_initFailed.store(false);
    g_initAttempts = 0;
    g_frameFaults = 0;
    g_pumpFaults.store(0);

    if (!InstallHooks()) return false;
    g_active.store(true);
    SC_INFO(kCh, "hooks installed; toggle key 0x%02X", vk);
    return true;
}

void Shutdown() {
    // Checked before taking the lifecycle lock: waiting for in-flight Present calls from inside one
    // would never finish, and blocking here on a concurrent Shutdown would stall its drain.
    if (t_inPresent) {
        SC_ERROR(kCh, "Shutdown called from the render thread; call it from another thread");
        return;
    }
    std::lock_guard<std::mutex> lifecycle(g_lifecycleMutex);
    if (!g_active.exchange(false)) return;
    SC_INFO(kCh, "shutting down");

    // 1. Hide the menu and give the game its cursor state back (done on the window thread).
    g_menuVisible.store(false, std::memory_order_release);
    const HWND hwnd = g_hwnd.load(std::memory_order_acquire);
    if (g_cursorForced.load()) {
        if (hwnd && GetWindowThreadProcessId(hwnd, nullptr) == GetCurrentThreadId()) {
            SyncCursor();
        } else {
            RequestCursorSync();
            const ULONGLONG deadline = GetTickCount64() + 250;
            while (g_cursorForced.load() && GetTickCount64() < deadline) Sleep(1);
            if (g_cursorForced.load()) SC_WARN(kCh, "window thread did not restore the cursor state in time");
        }
    }

    // 2. Stop new work, then wait for detours already running.
    g_shuttingDown.store(true, std::memory_order_release);
    DisableHooks();
    const bool presentDrained = WaitForZero(g_presentInFlight, 3000);
    if (!presentDrained) SC_ERROR(kCh, "Present still in flight after 3s");

    // 3. Restore the window procedure and wait for running WndProc calls (a modal move/size loop
    //    inside the game's WndProc can keep one alive for a while).
    UnsubclassWindow();
    const bool wndDrained = WaitForZero(g_wndInFlight, 2000);
    if (!wndDrained) SC_WARN(kCh, "WndProc still in flight after 2s (modal loop?)");
    Sleep(10);   // covers a thread that entered a detour but had not yet bumped the counter

    // 4. Tear down ImGui. If a Present never drained, leaking is safer than freeing in-use state.
    {
        std::unique_lock<std::recursive_timed_mutex> lk(g_imguiMutex);
        g_ready.store(false, std::memory_order_release);
        if (presentDrained) {
            DestroyImGui();
            g_uiInitDone = false;   // a later Init creates a fresh context that needs fonts/theme again
        } else {
            g_stateLeaked = true;
            SC_ERROR(kCh, "skipping ImGui teardown because the render thread did not drain");
        }
        g_swapchain = nullptr;
        g_hwnd.store(nullptr, std::memory_order_release);
    }
    g_keySwallowed.reset();
    g_mouseSwallowed = 0;
    g_imguiButtons = 0;
    g_eatNextChar = false;
    SC_INFO(kCh, "shut down (%llu frames drawn)", static_cast<unsigned long long>(g_frameCount.load()));
}

bool Ready() { return g_ready.load(std::memory_order_acquire); }
bool MenuVisible() { return g_menuVisible.load(std::memory_order_acquire); }

void SetMenuVisible(bool v) {
    if (g_menuVisible.exchange(v, std::memory_order_acq_rel) != v) RequestCursorSync();
}

int ToggleKey() { return g_toggleKey.load(std::memory_order_relaxed); }

void SetToggleKey(int vk) {
    if (vk <= 0 || vk > 0xFE) {
        SC_WARN(kCh, "ignoring invalid toggle key %d", vk);
        return;
    }
    if (g_toggleKey.exchange(vk) == vk) return;
    cfg::SetInt(kCfgToggleKey, vk);
    cfg::Save();
    SC_INFO(kCh, "toggle key set to 0x%02X", vk);
}

HWND__* Window() { return g_hwnd.load(std::memory_order_acquire); }
ID3D11Device* Device() { return g_device.load(std::memory_order_acquire); }
ID3D11DeviceContext* Context() { return g_context.load(std::memory_order_acquire); }
float DpiScale() { return g_dpiScale.load(std::memory_order_acquire); }
uint64_t FrameCount() { return g_frameCount.load(std::memory_order_relaxed); }

void SetGameThreadPump(PumpFn fn) {
    g_pump.store(fn, std::memory_order_release);
    g_pumpFaults.store(0);
}

} // namespace sc::overlay
