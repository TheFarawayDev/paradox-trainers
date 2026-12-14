// Paradox.exe: the game library and trainer window (milestones M3 and M4 of docs/platform/PLAN.md).
//
//   Paradox.exe                           the game library (catalog + installed games)
//   Paradox.exe <trainer.json>            open a cheat file (or --cheat-file <path>)
//   Paradox.exe --pid <n> <trainer.json>  attach to exactly that process
//   Paradox.exe --screenshot out.png ...  render harness: draws the window offscreen (WARP), saves
//                                         a PNG and exits; see core/args.h for its options
//
// Win32 + D3D11 + Dear ImGui, per-monitor DPI aware. The Engine lives in TrainerWindow; closing
// the window stops it, which unfreezes every value and restores every patch.
#include <windows.h>

#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi.h>
#include <shellapi.h>
#include <winhttp.h>
#include <shobjidl.h>
#include <wincodec.h>

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "core/args.h"
#include "core/keys.h"
#include "core/settings.h"
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "kit/kit.h"
#include "core/running.h"
#include "library_window.h"
#include "paradox/hotkeys.h"
#include "splash.h"
#include "trainer_window.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {

using paradox::app::AppArgs;
using paradox::app::LibraryWindow;
using paradox::app::TrainerWindow;

template <class T>
void SafeRelease(T*& p)
{
    if (p) {
        p->Release();
        p = nullptr;
    }
}

std::string Narrow(const std::wstring& w)
{
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring Widen(const std::string& s)
{
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// Messages for the render harness go to the inherited stderr (or the parent console).
void Report(const std::string& text)
{
    HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
    if (!h || h == INVALID_HANDLE_VALUE) {
        if (AttachConsole(ATTACH_PARENT_PROCESS)) h = GetStdHandle(STD_ERROR_HANDLE);
    }
    const std::string line = text + "\n";
    DWORD n = 0;
    if (h && h != INVALID_HANDLE_VALUE) WriteFile(h, line.data(), static_cast<DWORD>(line.size()), &n, nullptr);
}

// ============================================================================ D3D11
struct Gfx {
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    IDXGISwapChain* swapChain = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11Texture2D* offscreen = nullptr;   // render harness target

    void releaseTarget() { SafeRelease(rtv); }
    void release()
    {
        releaseTarget();
        SafeRelease(offscreen);
        SafeRelease(swapChain);
        SafeRelease(context);
        SafeRelease(device);
    }
};

bool CreateDevice(Gfx& g, HWND hwnd, bool warp)
{
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL got{};
    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    if (!hwnd) {
        return SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels, 3, D3D11_SDK_VERSION, &g.device, &got, &g.context));
    }
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    const D3D_DRIVER_TYPE type = warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE;
    return SUCCEEDED(D3D11CreateDeviceAndSwapChain(nullptr, type, nullptr, flags, levels, 3, D3D11_SDK_VERSION, &sd, &g.swapChain,
                                                   &g.device, &got, &g.context));
}

bool CreateSwapTarget(Gfx& g)
{
    ID3D11Texture2D* back = nullptr;
    if (FAILED(g.swapChain->GetBuffer(0, IID_PPV_ARGS(&back)))) return false;
    const HRESULT hr = g.device->CreateRenderTargetView(back, nullptr, &g.rtv);
    back->Release();
    return SUCCEEDED(hr);
}

bool CreateOffscreenTarget(Gfx& g, UINT w, UINT h)
{
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (FAILED(g.device->CreateTexture2D(&td, nullptr, &g.offscreen))) return false;
    return SUCCEEDED(g.device->CreateRenderTargetView(g.offscreen, nullptr, &g.rtv));
}

bool SavePng(const std::wstring& path, const uint8_t* bgra, UINT w, UINT h, UINT pitch, std::string& err)
{
    IWICImagingFactory* factory = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    bool ok = false;
    do {
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) { err = "WIC is not available"; break; }
        if (FAILED(factory->CreateStream(&stream)) || FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) { err = "cannot create " + Narrow(path); break; }
        if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) || FAILED(encoder->Initialize(stream, WICBitmapEncoderNoCache))) { err = "PNG encoder failed"; break; }
        if (FAILED(encoder->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr)) || FAILED(frame->SetSize(w, h))) { err = "PNG frame failed"; break; }
        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
        if (FAILED(frame->SetPixelFormat(&fmt)) || fmt != GUID_WICPixelFormat32bppBGRA) { err = "PNG pixel format not supported"; break; }
        if (FAILED(frame->WritePixels(h, pitch, pitch * h, const_cast<BYTE*>(bgra)))) { err = "writing pixels failed"; break; }
        if (FAILED(frame->Commit()) || FAILED(encoder->Commit())) { err = "saving the PNG failed"; break; }
        ok = true;
    } while (false);
    SafeRelease(frame);
    SafeRelease(encoder);
    SafeRelease(stream);
    SafeRelease(factory);
    return ok;
}

// Decodes an image file with WIC into an RGBA texture. 'blurred' scales it down to a tiny copy
// (stretched later, it looks like a blur: the glass backdrop of the game page).
std::optional<paradox::app::Texture> LoadTexture(ID3D11Device* device, const std::filesystem::path& file, bool blurred,
                                                 std::vector<ID3D11ShaderResourceView*>& owned)
{
    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapScaler* scaler = nullptr;
    IWICFormatConverter* conv = nullptr;
    std::optional<paradox::app::Texture> out;
    do {
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) break;
        if (FAILED(factory->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder))) break;
        if (FAILED(decoder->GetFrame(0, &frame))) break;
        UINT w = 0, h = 0;
        if (FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0 || w > 8192 || h > 8192) break;
        IWICBitmapSource* src = frame;
        if (blurred) {
            const UINT tw = 12, th = std::max<UINT>(1, static_cast<UINT>(std::lround(12.0 * h / w)));
            if (FAILED(factory->CreateBitmapScaler(&scaler)) || FAILED(scaler->Initialize(frame, tw, th, WICBitmapInterpolationModeFant))) break;
            src = scaler;
            w = tw;
            h = th;
        }
        if (FAILED(factory->CreateFormatConverter(&conv)) ||
            FAILED(conv->Initialize(src, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
            break;
        std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4);
        if (FAILED(conv->CopyPixels(nullptr, w * 4, static_cast<UINT>(px.size()), px.data()))) break;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{px.data(), w * 4, 0};
        ID3D11Texture2D* tex = nullptr;
        if (FAILED(device->CreateTexture2D(&td, &init, &tex))) break;
        ID3D11ShaderResourceView* srv = nullptr;
        const HRESULT hr = device->CreateShaderResourceView(tex, nullptr, &srv);
        tex->Release();
        if (FAILED(hr)) break;
        owned.push_back(srv);
        out = paradox::app::Texture{reinterpret_cast<ImTextureID>(srv), static_cast<int>(w), static_cast<int>(h)};
    } while (false);
    SafeRelease(conv);
    SafeRelease(scaler);
    SafeRelease(frame);
    SafeRelease(decoder);
    SafeRelease(factory);
    return out;
}

paradox::app::DetectSources SourcesFrom(const AppArgs& a, bool harness)
{
    paradox::app::DetectSources s;
    s.steamRoot = a.steamRoot;
    s.epicFile = a.epicFile;
    s.gogFixture = a.gogFile;
    if (a.noDetect) s.steam = s.epic = s.gog = false;
    // The harness never looks at the machine's real stores: only fixture roots it is given.
    if (harness) {
        s.steam = !a.steamRoot.empty() && !a.noDetect;
        s.epic = !a.epicFile.empty() && !a.noDetect;
        s.gog = !a.gogFile.empty() && !a.noDetect;
    }
    return s;
}

bool IsElevated()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION e{};
    DWORD n = 0;
    const bool r = GetTokenInformation(token, TokenElevation, &e, sizeof(e), &n) && e.TokenIsElevated;
    CloseHandle(token);
    return r;
}

// Windows' "Animation effects" setting (Accessibility > Visual effects).
bool WindowsAnimationsOn()
{
    BOOL on = TRUE;
    if (!SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0)) return true;
    return on != FALSE;
}

paradox::app::LibraryOptions LibraryOptionsFrom(const AppArgs& a, const std::filesystem::path& settings, bool harness)
{
    paradox::app::LibraryOptions lo;
    lo.settingsRoot = settings;
    lo.catalogFile = a.catalog;
    lo.sources = SourcesFrom(a, harness);
    lo.devArg = a.dev;
    lo.harness = harness;
    if (harness) lo.pluginState = a.pluginState;
    if (harness) {
        // The harness never lists the machine's processes: only the names it is given.
        if (a.processesGiven) {
            const std::vector<paradox::app::ProcessEntry> list = paradox::app::parseProcessList(a.processes);
            lo.processes = [list] { return list; };
            lo.processPollMs = 0;
        }
    } else {
        lo.processes = [] { return paradox::app::listProcesses(); };
        lo.processPollMs = 2000;
        lo.elevated = IsElevated();
    }
    return lo;
}

void SetupImGui(float scale)
{
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;   // no imgui.ini next to the exe
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    paradox::ui::theme::Setup(scale);
}

// ============================================================================ window mode
constexpr UINT WM_APP_CAPTURE = WM_APP + 1;

constexpr UINT WM_APP_TRAY = WM_APP + 2;

HWND g_hwnd = nullptr;
TrainerWindow* g_app = nullptr;
LibraryWindow* g_lib = nullptr;   // library mode only: the window settings (tray) come from it
HHOOK g_hook = nullptr;
UINT g_resizeW = 0, g_resizeH = 0;
float g_dpiScale = 1.0f;
float g_pendingScale = 0.0f;
std::wstring g_dropPath;

// While the hotkey editor captures, a low-level keyboard hook sees every key before RegisterHotKey
// does, so the editor also gets keys the engine (or another program) owns. The key is swallowed
// and handed to the window thread.
LRESULT CALLBACK CaptureHook(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && g_app && g_app->capturing() && GetForegroundWindow() == g_hwnd && (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN)) {
        const auto* k = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lp);
        if (!paradox::app::isModifierVk(k->vkCode)) {
            const bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
            const bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
            const bool alt = (k->flags & LLKHF_ALTDOWN) != 0;
            PostMessageW(g_hwnd, WM_APP_CAPTURE, k->vkCode, (ctrl ? 1 : 0) | (shift ? 2 : 0) | (alt ? 4 : 0));
            return 1;
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

// ---------------------------------------------------------------- notification area (tray)
NOTIFYICONDATAW g_nid{};
bool g_trayShown = false;
bool g_trayHintShown = false;
UINT g_taskbarCreated = 0;

void TrayAdd()
{
    if (g_trayShown) return;
    g_nid = NOTIFYICONDATAW{};
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_hwnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
    g_nid.uCallbackMessage = WM_APP_TRAY;
    g_nid.hIcon = reinterpret_cast<HICON>(GetClassLongPtrW(g_hwnd, GCLP_HICON));
    if (!g_nid.hIcon) g_nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(g_nid.szTip, L"Paradox");
    if (!Shell_NotifyIconW(NIM_ADD, &g_nid)) return;
    g_nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &g_nid);
    g_trayShown = true;
}

void TrayRemove()
{
    if (!g_trayShown) return;
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
    g_trayShown = false;
}

void TrayNotify(const std::wstring& title, const std::wstring& text)
{
    if (!g_trayShown) return;
    NOTIFYICONDATAW n = g_nid;
    n.uFlags = NIF_INFO;
    n.dwInfoFlags = NIIF_INFO | NIIF_RESPECT_QUIET_TIME;
    wcsncpy_s(n.szInfoTitle, title.c_str(), _TRUNCATE);
    wcsncpy_s(n.szInfo, text.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &n);
}

void HideToTray()
{
    TrayAdd();
    if (g_trayShown) ShowWindow(g_hwnd, SW_HIDE);
    else ShowWindow(g_hwnd, SW_MINIMIZE);   // no notification area (Explorer not running): minimize instead
}

void RestoreFromTray()
{
    ShowWindow(g_hwnd, IsIconic(g_hwnd) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(g_hwnd);
    TrayRemove();
}

void TrayMenu(POINT at)
{
    HMENU m = CreatePopupMenu();
    if (!m) return;
    std::wstring status = L"No trainer open";
    if (g_app && g_app->hasFile()) {
        const auto* cf = g_app->cheatFile();
        const std::string name = cf && !cf->game.name.empty() ? cf->game.name : std::string("Trainer");
        status = Widen(name + (g_app->attached() ? ": attached" : ": not attached"));
    }
    AppendMenuW(m, MF_STRING | MF_GRAYED, 0, status.c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, 1, L"Open Paradox");
    AppendMenuW(m, MF_STRING, 2, L"Quit Paradox");
    SetMenuDefaultItem(m, 1, FALSE);
    SetForegroundWindow(g_hwnd);   // so the menu closes when clicking elsewhere
    const int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, at.x, at.y, 0, g_hwnd, nullptr);
    DestroyMenu(m);
    if (cmd == 1) RestoreFromTray();
    else if (cmd == 2) DestroyWindow(g_hwnd);   // WM_DESTROY ends the loop; cheats are turned off on the way out
}

// Paradox in the user's own startup list (HKCU Run), started minimized.
std::string SetStartWithWindows(bool on)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS)
        return "the startup list cannot be opened";
    LONG r = ERROR_SUCCESS;
    if (on) {
        wchar_t exe[MAX_PATH * 4];
        const DWORD n = GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
        if (n == 0 || n >= std::size(exe)) {
            RegCloseKey(key);
            return "the path of Paradox.exe is unknown";
        }
        const std::wstring value = L"\"" + std::wstring(exe, n) + L"\" --minimized";
        r = RegSetValueExW(key, L"Paradox", 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()), static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    } else {
        r = RegDeleteValueW(key, L"Paradox");
        if (r == ERROR_FILE_NOT_FOUND) r = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    return r == ERROR_SUCCESS ? std::string() : "Windows error " + std::to_string(r);
}

SIZE MinWindowSize(HWND hwnd)
{
    const UINT dpi = GetDpiForWindow(hwnd);
    RECT r{0, 0, MulDiv(paradox::app::kMinWidth, static_cast<int>(dpi), 96), MulDiv(paradox::app::kMinHeight, static_cast<int>(dpi), 96)};
    AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
    return SIZE{r.right - r.left, r.bottom - r.top};
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_APP_CAPTURE) {
        if (g_app) g_app->captureKeyEvent(static_cast<uint32_t>(wp), (lp & 1) != 0, (lp & 2) != 0, (lp & 4) != 0);
        return 0;
    }
    // Without the hook (it could not be installed), the editor still gets the window's own keys.
    if (g_app && g_app->capturing() && !g_hook && (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN)) {
        const auto vk = static_cast<uint32_t>(wp);
        if (!paradox::app::isModifierVk(vk))
            g_app->captureKeyEvent(vk, (GetKeyState(VK_CONTROL) & 0x8000) != 0, (GetKeyState(VK_SHIFT) & 0x8000) != 0,
                                   (GetKeyState(VK_MENU) & 0x8000) != 0);
        return 0;
    }
    if (msg == WM_APP_TRAY) {
        switch (LOWORD(lp)) {
        case NIN_SELECT:
        case NIN_KEYSELECT:
        case WM_LBUTTONDBLCLK: RestoreFromTray(); break;
        case WM_CONTEXTMENU: TrayMenu(POINT{static_cast<short>(LOWORD(wp)), static_cast<short>(HIWORD(wp))}); break;
        default: break;
        }
        return 0;
    }
    if (g_taskbarCreated && msg == g_taskbarCreated && g_trayShown) {   // Explorer restarted: put the icon back
        g_trayShown = false;
        TrayAdd();
        return 0;
    }
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return 1;
    switch (msg) {
    case WM_CLOSE:
        if (g_lib && g_lib->appSettings().closeToTray) {
            HideToTray();
            if (!g_trayHintShown) {
                g_trayHintShown = true;
                TrayNotify(L"Paradox is still running", L"Cheats that are on and their hotkeys keep working. Quit from this icon's menu.");
            }
            return 0;
        }
        break;
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) {
            g_resizeW = LOWORD(lp);
            g_resizeH = HIWORD(lp);
        }
        return 0;
    case WM_GETMINMAXINFO: {
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
        const SIZE s = MinWindowSize(hwnd);
        mmi->ptMinTrackSize.x = s.cx;
        mmi->ptMinTrackSize.y = s.cy;
        return 0;
    }
    case WM_DPICHANGED: {
        g_pendingScale = HIWORD(wp) / 96.0f;
        const RECT* r = reinterpret_cast<const RECT*>(lp);
        SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE && g_app) g_app->cancelCapture();
        break;
    case WM_DROPFILES: {
        HDROP drop = reinterpret_cast<HDROP>(wp);
        wchar_t path[MAX_PATH * 4];
        if (DragQueryFileW(drop, 0, path, static_cast<UINT>(std::size(path)))) g_dropPath = path;
        DragFinish(drop);
        return 0;
    }
    case WM_SYSCOMMAND:
        if ((wp & 0xfff0) == SC_KEYMENU) return 0;   // no Alt menu beep
        if ((wp & 0xfff0) == SC_MINIMIZE && g_lib && g_lib->appSettings().minimizeToTray) {
            HideToTray();
            return 0;
        }
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

std::optional<std::filesystem::path> PickCheatFile(HWND owner)
{
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return std::nullopt;
    const COMDLG_FILTERSPEC types[] = {{L"Cheat files (*.json)", L"*.json"}, {L"All files", L"*.*"}};
    dlg->SetFileTypes(2, types);
    dlg->SetTitle(L"Open cheat file");
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_FILEMUSTEXIST | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    std::optional<std::filesystem::path> out;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR p = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p) {
                out = std::filesystem::path(p);
                CoTaskMemFree(p);
            }
            item->Release();
        }
    }
    dlg->Release();
    return out;
}

std::optional<std::filesystem::path> PickExe(HWND owner)
{
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return std::nullopt;
    const COMDLG_FILTERSPEC types[] = {{L"Games (*.exe)", L"*.exe"}};
    dlg->SetFileTypes(1, types);
    dlg->SetTitle(L"Add a game: pick its exe");
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_FILEMUSTEXIST | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    std::optional<std::filesystem::path> out;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR p = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p) {
                out = std::filesystem::path(p);
                CoTaskMemFree(p);
            }
            item->Release();
        }
    }
    dlg->Release();
    return out;
}

// GET over https, for game covers. Only Steam's image server is allowed; the body is capped.
bool HttpsGet(const std::string& url, std::string& bytes)
{
    bytes.clear();
    static const char kPrefix[] = "https://cdn.cloudflare.steamstatic.com/";
    if (url.rfind(kPrefix, 0) != 0) return false;
    const std::wstring host = L"cdn.cloudflare.steamstatic.com";
    const std::wstring path(url.begin() + (sizeof(kPrefix) - 2), url.end());   // from the slash after the host
    bool ok = false;
    HINTERNET session = WinHttpOpen(L"Paradox", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET connect = session ? WinHttpConnect(session, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0) : nullptr;
    HINTERNET request = connect ? WinHttpOpenRequest(connect, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                                : nullptr;
    if (request) {
        WinHttpSetTimeouts(request, 8000, 8000, 8000, 15000);
        DWORD status = 0, len = sizeof(status);
        if (WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(request, nullptr) &&
            WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &len,
                                WINHTTP_NO_HEADER_INDEX) &&
            status == 200) {
            ok = true;
            char buf[16384];
            for (;;) {
                DWORD got = 0;
                if (!WinHttpReadData(request, buf, sizeof(buf), &got)) {
                    ok = false;
                    break;
                }
                if (got == 0) break;
                bytes.append(buf, got);
                if (bytes.size() > paradox::app::kMaxCoverBytes) {
                    ok = false;
                    break;
                }
            }
        }
    }
    if (request) WinHttpCloseHandle(request);
    if (connect) WinHttpCloseHandle(connect);
    if (session) WinHttpCloseHandle(session);
    if (!ok) bytes.clear();
    return ok;
}

std::string ShellOpen(const std::wstring& target, const std::wstring& workDir)
{
    const auto r = reinterpret_cast<INT_PTR>(ShellExecuteW(g_hwnd, L"open", target.c_str(), nullptr, workDir.empty() ? nullptr : workDir.c_str(), SW_SHOWNORMAL));
    if (r > 32) return {};
    return r == SE_ERR_NOASSOC ? "no program is registered for it (is the store's launcher installed?)" : "Windows error " + std::to_string(r);
}

int RunWindow(const AppArgs& args, const std::filesystem::path& settings)
{
    const HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hbrBackground = CreateSolidBrush(RGB(0x0B, 0x0F, 0x14));
    wc.lpszClassName = L"ParadoxTrainerWindow";
    RegisterClassExW(&wc);
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"Paradox", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1280, 800, nullptr, nullptr, inst, nullptr);
    if (!g_hwnd) return 1;

    // Size for the window's monitor DPI, centred on its work area and within it.
    const UINT dpi = GetDpiForWindow(g_hwnd);
    g_dpiScale = dpi / 96.0f;
    {
        RECT r{0, 0, MulDiv(paradox::app::kDefaultWidth, static_cast<int>(dpi), 96), MulDiv(paradox::app::kDefaultHeight, static_cast<int>(dpi), 96)};
        AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        const RECT& wa = mi.rcWork;
        const int w = std::min<int>(r.right - r.left, wa.right - wa.left);
        const int h = std::min<int>(r.bottom - r.top, wa.bottom - wa.top);
        SetWindowPos(g_hwnd, nullptr, wa.left + (wa.right - wa.left - w) / 2, wa.top + (wa.bottom - wa.top - h) / 2, w, h, SWP_NOZORDER);
    }
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(g_hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
    const COLORREF caption = RGB(0x0D, 0x12, 0x18);
    DwmSetWindowAttribute(g_hwnd, 35 /* DWMWA_CAPTION_COLOR */, &caption, sizeof(caption));

    Gfx gfx;
    if (!CreateDevice(gfx, g_hwnd, false) && !CreateDevice(gfx, g_hwnd, true)) {
        MessageBoxW(g_hwnd, L"Direct3D 11 could not be started.", L"Paradox", MB_ICONERROR);
        return 1;
    }
    CreateSwapTarget(gfx);
    DragAcceptFiles(g_hwnd, TRUE);
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    // Window settings are read before the window shows (library mode; a cheat file argument opens
    // the plain trainer window, which has none of them).
    paradox::app::AppSettings early;
    if (args.cheatFile.empty()) paradox::app::loadAppSettings(paradox::app::appSettingsPath(settings), early);
    if (args.cheatFile.empty() && early.startWithWindows) SetStartWithWindows(true);   // keep the entry on this exe's current path
    const bool startMin = args.cheatFile.empty() && (args.minimized || early.startMinimized);
    if (startMin && (early.minimizeToTray || early.closeToTray)) {
        TrayAdd();
        if (!g_trayShown) ShowWindow(g_hwnd, SW_SHOWMINNOACTIVE);
    } else {
        ShowWindow(g_hwnd, startMin ? SW_SHOWMINNOACTIVE : SW_SHOWDEFAULT);
        UpdateWindow(g_hwnd);
    }

    SetupImGui(g_dpiScale);
    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX11_Init(gfx.device, gfx.context);

    {
        paradox::app::WindowOptions wo;
        wo.settingsRoot = settings;
        wo.hotkeys = args.hotkeys;
        wo.pid = args.pid;
        TrainerWindow app(wo);
        g_app = &app;
        std::vector<ID3D11ShaderResourceView*> textures;
        std::optional<LibraryWindow> lib;
        if (!args.cheatFile.empty()) {
            app.open(args.cheatFile);
        } else {
            paradox::app::LibraryPlatform pf;
            pf.loadTexture = [&](const std::filesystem::path& f, bool blurred) { return LoadTexture(gfx.device, f, blurred, textures); };
            pf.launch = [](const paradox::app::LaunchTarget& t) { return ShellOpen(t.target, t.workDir.wstring()); };
            pf.openFolder = [](const std::filesystem::path& f) { return ShellOpen(f.wstring(), {}); };
            pf.openUrl = [](const std::string& url) {
                // Only Paradox's own https pages.
                if (url.rfind("https://thefarawaydev.github.io/", 0) != 0) return std::string("not a Paradox page");
                return ShellOpen(std::wstring(url.begin(), url.end()), {});
            };
            pf.setStartWithWindows = [](bool on) { return SetStartWithWindows(on); };
            // In-game trainers. The store is asked to start the game from the loader's worker thread,
            // which needs COM for the shell.
            pf.pluginOps = [](std::function<std::string()> start) {
                return paradox::app::windowsPluginOps([start = std::move(start)]() -> std::string {
                    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
                    std::string err = start();
                    if (SUCCEEDED(hr)) CoUninitialize();
                    return err;
                });
            };
            pf.pluginLoaded = [](uint32_t pid, const std::filesystem::path& dll) {
                return paradox::app::windowsPluginOps({}).loaded(pid, dll) == 1;
            };
            pf.download = HttpsGet;
            lib.emplace(LibraryOptionsFrom(args, settings, false), app, std::move(pf));
            g_lib = &*lib;
        }
        std::wstring title;
        paradox::app::Splash splash;
        bool wantSplash = lib && lib->startupAnimation() && !args.noSplash && !startMin && WindowsAnimationsOn();
        uint64_t noticeSerial = lib ? lib->noticeSerial() : 0;
        auto lastTick = std::chrono::steady_clock::now();
        bool motionAllowed = WindowsAnimationsOn();
        int motionCheck = 0;
        paradox::ui::w::PinMotion(8.0);   // a pleasant starting arrangement of the lights

        bool done = false;
        while (!done) {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
                if (msg.message == WM_QUIT) done = true;
            }
            if (done) break;
            if (IsIconic(g_hwnd) || !IsWindowVisible(g_hwnd)) {
                // Minimized or in the notification area: no frames, but running games and the
                // trainer's status are still followed twice a second, and messages become
                // notifications while hidden.
                MsgWaitForMultipleObjects(0, nullptr, FALSE, 250, QS_ALLINPUT);
                const auto now = std::chrono::steady_clock::now();
                if (lib && now - lastTick >= std::chrono::milliseconds(500)) {
                    lastTick = now;
                    lib->tick();
                    if (lib->noticeSerial() != noticeSerial) {
                        noticeSerial = lib->noticeSerial();
                        if (g_trayShown) TrayNotify(L"Paradox", Widen(lib->notice()));
                    }
                }
                continue;
            }
            if (lib) noticeSerial = lib->noticeSerial();   // seen in the window itself
            if (g_resizeW && g_resizeH) {
                gfx.releaseTarget();
                gfx.swapChain->ResizeBuffers(0, g_resizeW, g_resizeH, DXGI_FORMAT_UNKNOWN, 0);
                g_resizeW = g_resizeH = 0;
                CreateSwapTarget(gfx);
            }
            if (g_pendingScale > 0.0f) {
                g_dpiScale = g_pendingScale;
                g_pendingScale = 0.0f;
                ImGui_ImplDX11_InvalidateDeviceObjects();
                paradox::ui::theme::Setup(g_dpiScale);
            }
            // The keyboard hook exists only while the hotkey editor is capturing.
            if (app.capturing() && !g_hook) g_hook = SetWindowsHookExW(WH_KEYBOARD_LL, CaptureHook, inst, 0);
            if (!app.capturing() && g_hook) {
                UnhookWindowsHookEx(g_hook);
                g_hook = nullptr;
            }

            ImGui_ImplDX11_NewFrame();
            ImGui_ImplWin32_NewFrame();
            ImGui::NewFrame();
            // The backdrop's lights move unless the user (Settings) or Windows (Animation effects) says no.
            if (++motionCheck >= 120) {
                motionCheck = 0;
                motionAllowed = WindowsAnimationsOn();
            }
            paradox::ui::w::AdvanceMotion(ImGui::GetIO().DeltaTime, motionAllowed && (!lib || lib->backgroundAnimation()));
            // The startup animation starts on the first frame (after fonts are built), so its first
            // second is not lost to start-up work.
            if (wantSplash) {
                splash.start(ImGui::GetTime());
                wantSplash = false;
            }
            if (lib) lib->hideBrand(splash.showsBrand(ImGui::GetTime()));
            if (lib) lib->draw();
            else app.draw();
            if (splash.active() && lib) splash.draw(ImGui::GetTime(), lib->splashSteps());
            ImGui::Render();
            const float clear[4] = {0x0B / 255.0f, 0x0F / 255.0f, 0x14 / 255.0f, 1.0f};
            gfx.context->OMSetRenderTargets(1, &gfx.rtv, nullptr);
            gfx.context->ClearRenderTargetView(gfx.rtv, clear);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            gfx.swapChain->Present(1, 0);

            if (!g_dropPath.empty()) {
                if (lib) lib->openCheatFile(g_dropPath);
                else app.open(g_dropPath);
                g_dropPath.clear();
            }
            if (app.takeOpenRequest()) {
                if (const auto path = PickCheatFile(g_hwnd)) {
                    if (lib) lib->openCheatFile(*path);
                    else app.open(*path);
                }
            }
            if (lib && lib->takeAddGameRequest()) {
                if (const auto exe = PickExe(g_hwnd)) lib->addGame(*exe);
            }
            const std::wstring t = Widen(lib ? lib->windowTitle() : app.windowTitle());
            if (t != title) {
                SetWindowTextW(g_hwnd, t.c_str());
                title = t;
            }
        }
        if (g_hook) {
            UnhookWindowsHookEx(g_hook);
            g_hook = nullptr;
        }
        TrayRemove();
        app.close();   // stop the engine: patches restored before the window goes away
        g_app = nullptr;
        g_lib = nullptr;
        lib.reset();
        for (ID3D11ShaderResourceView* t : textures) t->Release();
    }
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    gfx.release();
    DestroyWindow(g_hwnd);
    UnregisterClassW(wc.lpszClassName, inst);
    return 0;
}

// ============================================================================ render harness
int RunScreenshot(const AppArgs& args, const std::filesystem::path& settings)
{
    const UINT w = static_cast<UINT>(std::lround(args.width * args.scale));
    const UINT h = static_cast<UINT>(std::lround(args.height * args.scale));
    Gfx gfx;
    if (!CreateDevice(gfx, nullptr, true) || !CreateOffscreenTarget(gfx, w, h)) {
        Report("error: cannot create a WARP Direct3D 11 device");
        return 2;
    }
    SetupImGui(args.scale);
    ImGui_ImplDX11_Init(gfx.device, gfx.context);
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(w), static_cast<float>(h));
    io.BackendPlatformName = "paradox_offscreen";

    int exitCode = 0;
    {
        paradox::app::WindowOptions wo;
        wo.settingsRoot = settings;
        wo.hotkeys = args.hotkeys;
        wo.pid = args.pid;
        TrainerWindow app(wo);
        std::vector<ID3D11ShaderResourceView*> textures;
        std::optional<LibraryWindow> lib;
        if (!args.cheatFile.empty()) {
            app.open(args.cheatFile);
        } else {
            paradox::app::LibraryPlatform pf;
            pf.loadTexture = [&](const std::filesystem::path& f, bool blurred) { return LoadTexture(gfx.device, f, blurred, textures); };
            lib.emplace(LibraryOptionsFrom(args, settings, true), app, std::move(pf));
            if (!args.search.empty()) lib->setSearch(args.search);
            if (args.page.rfind("game:", 0) == 0) {
                if (!lib->openGame(args.page.substr(5))) Report("note: no game " + args.page.substr(5) + " in the library");
            } else if (!args.page.empty()) {
                lib->showPage(args.page);
            }
            if (!args.ask.empty()) lib->ask(args.ask);
        }
        paradox::app::Splash splash;

        using Clock = std::chrono::steady_clock;
        const auto start = Clock::now();
        std::optional<Clock::time_point> actionsAt;
        paradox::ui::w::PinMotion(8.0);   // the backdrop stands still in screenshots
        auto renderFrame = [&](bool capture) -> bool {
            io.DeltaTime = 1.0f / 60.0f;
            if (args.mouseX >= 0) io.AddMousePosEvent(args.mouseX * args.scale, args.mouseY * args.scale);
            else io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
            ImGui_ImplDX11_NewFrame();
            ImGui::NewFrame();
            if (lib) lib->hideBrand(args.splashAt >= 0 && args.splashAt < paradox::app::Splash::kLength);
            if (lib) lib->draw();
            else app.draw();
            if (args.splashAt >= 0 && lib) splash.drawAt(args.splashAt, lib->splashSteps());
            ImGui::Render();
            const float clear[4] = {0x0B / 255.0f, 0x0F / 255.0f, 0x14 / 255.0f, 1.0f};
            gfx.context->OMSetRenderTargets(1, &gfx.rtv, nullptr);
            gfx.context->ClearRenderTargetView(gfx.rtv, clear);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            if (!capture) return true;
            D3D11_TEXTURE2D_DESC td{};
            gfx.offscreen->GetDesc(&td);
            td.Usage = D3D11_USAGE_STAGING;
            td.BindFlags = 0;
            td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ID3D11Texture2D* staging = nullptr;
            if (FAILED(gfx.device->CreateTexture2D(&td, nullptr, &staging))) return false;
            gfx.context->CopyResource(staging, gfx.offscreen);
            D3D11_MAPPED_SUBRESOURCE map{};
            bool ok = false;
            if (SUCCEEDED(gfx.context->Map(staging, 0, D3D11_MAP_READ, 0, &map))) {
                std::vector<uint8_t> px(static_cast<size_t>(map.RowPitch) * h);
                std::memcpy(px.data(), map.pData, px.size());
                gfx.context->Unmap(staging, 0);
                for (size_t i = 3; i < px.size(); i += 4) px[i] = 0xFF;   // opaque
                std::error_code ec;
                const std::filesystem::path out(args.screenshot);
                if (out.has_parent_path()) std::filesystem::create_directories(out.parent_path(), ec);
                std::string err;
                ok = SavePng(args.screenshot, px.data(), w, h, map.RowPitch, err);
                if (!ok) Report("error: " + err);
            }
            staging->Release();
            return ok;
        };

        int frames = 0;
        for (;;) {
            renderFrame(false);
            ++frames;
            const auto now = Clock::now();
            const bool settled = lib ? lib->settled() : app.settled();
            if (!actionsAt && (settled || now - start > std::chrono::seconds(6))) {
                app.pollNow();
                if (!(lib ? lib->settled() : app.settled())) Report("note: the engine did not attach within 6 s");
                for (const std::string& id : args.toggles)
                    if (const std::string e = app.harnessToggle(id); !e.empty()) Report("toggle " + id + ": " + e);
                for (const std::string& id : args.presses)
                    if (const std::string e = app.harnessPress(id); !e.empty()) Report("press " + id + ": " + e);
                for (const auto& [id, v] : args.sets)
                    if (const std::string e = app.harnessSet(id, v); !e.empty()) Report("set " + id + ": " + e);
                if (args.show == "signatures") app.harnessShowSignatures();
                if (args.show == "presets") app.harnessShowPresets();
                if (!args.capture.empty()) {
                    app.harnessCapture(args.capture);
                    // A key press for the hotkey editor, through the same path as the keyboard hook.
                    if (args.key == "Esc") {
                        app.captureKeyEvent(VK_ESCAPE, false, false, false);
                    } else if (!args.key.empty()) {
                        std::string err;
                        if (const auto hk = paradox::parseHotkey(args.key, &err)) app.captureKeyEvent(hk->vk, hk->ctrl, hk->shift, hk->alt);
                        else Report("key " + args.key + ": " + err);
                    }
                }
                actionsAt = now;
            }
            if (actionsAt && frames >= args.frames && now - *actionsAt >= std::chrono::milliseconds(args.delayMs)) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
        if (!renderFrame(true)) exitCode = 3;
        else Report("wrote " + Narrow(args.screenshot) + " (" + std::to_string(w) + "x" + std::to_string(h) + ", " + std::to_string(frames + 1) + " frames)");
        app.close();
        lib.reset();
        for (ID3D11ShaderResourceView* t : textures) t->Release();
    }
    ImGui_ImplDX11_Shutdown();
    ImGui::DestroyContext();
    gfx.release();
    return exitCode;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);   // the manifest says the same
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::wstring> list;
    for (int i = 1; i < argc; ++i) list.emplace_back(argv[i]);
    if (argv) LocalFree(argv);
    const AppArgs args = paradox::app::parseArgs(list);
    if (!args.error.empty() || args.help) {
        const std::string text = (args.error.empty() ? std::string() : "error: " + args.error + "\n\n") + paradox::app::usageText();
        if (!args.screenshot.empty()) Report(text);
        else MessageBoxW(nullptr, Widen(text).c_str(), L"Paradox", args.error.empty() ? MB_ICONINFORMATION : MB_ICONERROR);
        return args.error.empty() ? 0 : 2;
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const std::filesystem::path settings = paradox::app::settingsRoot(args.settingsDir);
    const int rc = args.screenshot.empty() ? RunWindow(args, settings) : RunScreenshot(args, settings);
    CoUninitialize();
    return rc;
}
