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
#include <mmsystem.h>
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
#include "core/fit.h"
#include "core/keys.h"
#include "core/settings.h"
#include "core/sounds.h"
#include "core/update.h"
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "kit/frame.h"
#include "kit/gfx.h"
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
using namespace paradox::ui::gfx;   // the Direct3D device, its targets and PNG saving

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

bool IsInstalledCopy();

paradox::app::LibraryOptions LibraryOptionsFrom(const AppArgs& a, const std::filesystem::path& settings, bool harness)
{
    paradox::app::LibraryOptions lo;
    lo.settingsRoot = settings;
    lo.catalogFile = a.catalog;
    lo.sources = SourcesFrom(a, harness);
    lo.devArg = a.dev;
    lo.harness = harness;
    if (harness) lo.pluginState = a.pluginState;
    if (harness) lo.updateState = a.updateState;
    lo.installed = !harness && IsInstalledCopy();
    lo.noUpdate = a.noUpdate;
    lo.updated = a.updated;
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
    paradox::ui::frame::Enable();   // room for the title strip in the shell
}

// ============================================================================ window mode
// A hotkey tone (core/sounds.h), played from memory: no sound files. The three tones are built
// once and stay alive for the whole run, which SND_ASYNC needs. Only the window plays them.
void PlayTone(paradox::app::Tone tone)
{
    using paradox::app::Tone;
    static const std::vector<uint8_t> wavs[3] = {paradox::app::toneWav(Tone::On), paradox::app::toneWav(Tone::Off), paradox::app::toneWav(Tone::Fail)};
    const std::vector<uint8_t>* wav = tone == Tone::On ? &wavs[0] : tone == Tone::Off ? &wavs[1] : tone == Tone::Fail ? &wavs[2] : nullptr;
    if (!wav || wav->empty()) return;
    PlaySoundW(reinterpret_cast<LPCWSTR>(wav->data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

constexpr UINT WM_APP_CAPTURE = WM_APP + 1;

constexpr UINT WM_APP_TRAY = WM_APP + 2;

HWND g_hwnd = nullptr;
TrainerWindow* g_app = nullptr;
LibraryWindow* g_lib = nullptr;   // library mode only: the window settings (tray) come from it
HHOOK g_hook = nullptr;
UINT g_resizeW = 0, g_resizeH = 0;
float g_dpiScale = 1.0f;
float g_pendingScale = 0.0f;
float g_fitScale = 1.0f;     // on top of the DPI scale, from the window's size (core/fit.h)
bool g_sizing = false;       // the user is dragging the window's edge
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
    return paradox::ui::frame::WindowSizeFor(hwnd, MulDiv(paradox::app::kMinWidth, static_cast<int>(dpi), 96),
                                             MulDiv(paradox::app::kMinHeight, static_cast<int>(dpi), 96));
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
    if (LRESULT framed = 0; paradox::ui::frame::HandleMessage(hwnd, msg, wp, lp, &framed)) return framed;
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
    case WM_ENTERSIZEMOVE: g_sizing = true; break;
    case WM_EXITSIZEMOVE: g_sizing = false; break;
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

// GET over https with a capped body. 'progress' (may be empty) gets the bytes so far and the
// total when the server names it; returning false stops the download.
bool HttpsFetch(const std::string& url, std::string& bytes, size_t maxBytes, const std::function<bool(uint64_t, uint64_t)>& progress)
{
    bytes.clear();
    static const char kScheme[] = "https://";
    if (url.rfind(kScheme, 0) != 0) return false;
    const size_t slash = url.find('/', sizeof(kScheme) - 1);
    if (slash == std::string::npos) return false;
    const std::wstring host(url.begin() + (sizeof(kScheme) - 1), url.begin() + static_cast<std::ptrdiff_t>(slash));
    const std::wstring path(url.begin() + static_cast<std::ptrdiff_t>(slash), url.end());
    bool ok = false;
    HINTERNET session = WinHttpOpen(L"Paradox", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET connect = session ? WinHttpConnect(session, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0) : nullptr;
    HINTERNET request = connect ? WinHttpOpenRequest(connect, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                                : nullptr;
    if (request) {
        WinHttpSetTimeouts(request, 8000, 8000, 8000, 15000);
        DWORD status = 0, len = sizeof(status);
        // Redirects stay on https (a release file is served from another host of the same site).
        DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
        WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects));
        if (WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(request, nullptr) &&
            WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &len,
                                WINHTTP_NO_HEADER_INDEX) &&
            status == 200) {
            ok = true;
            DWORD total = 0, totalLen = sizeof(total);
            if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &total, &totalLen, WINHTTP_NO_HEADER_INDEX))
                total = 0;
            char buf[16384];
            for (;;) {
                DWORD got = 0;
                if (!WinHttpReadData(request, buf, sizeof(buf), &got)) {
                    ok = false;
                    break;
                }
                if (got == 0) break;
                bytes.append(buf, got);
                if (bytes.size() > maxBytes || (progress && !progress(bytes.size(), total))) {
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

// Game covers: only Steam's image server.
bool HttpsGet(const std::string& url, std::string& bytes)
{
    if (url.rfind("https://cdn.cloudflare.steamstatic.com/", 0) != 0) return false;
    return HttpsFetch(url, bytes, paradox::app::kMaxCoverBytes, {});
}

// Updates: only the release list and the release files of Paradox itself.
bool UpdateGet(const std::string& url, std::string& bytes, size_t maxBytes, const std::function<bool(uint64_t, uint64_t)>& progress)
{
    if (url != paradox::app::kLatestReleaseUrl && url.rfind(paradox::app::kReleaseDownloadPrefix, 0) != 0) return false;
    return HttpsFetch(url, bytes, maxBytes, progress);
}

std::filesystem::path ExeDir()
{
    wchar_t buf[MAX_PATH * 4];
    const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (n == 0 || n >= std::size(buf)) return {};
    return std::filesystem::path(std::wstring(buf, n)).parent_path();
}

// True when the installer put this copy here (it leaves its list of files next to the app).
bool IsInstalledCopy()
{
    const std::filesystem::path dir = ExeDir();
    std::error_code ec;
    return !dir.empty() && std::filesystem::is_regular_file(dir / L"install.manifest", ec);
}

// Hands over to a downloaded installer: it waits for this Paradox to close, replaces the files
// in this folder and starts Paradox again. "" or why it could not be started.
std::string StartUpdateInstaller(const std::filesystem::path& installer, bool minimized)
{
    const std::filesystem::path dir = ExeDir();
    if (dir.empty()) return "the folder of Paradox is unknown";
    std::wstring cmd = L"\"" + installer.wstring() + L"\" /UPDATE /WAITPID=" + std::to_wstring(GetCurrentProcessId()) + L" \"/D=" + dir.wstring() + L"\"";
    if (minimized) cmd += L" /MIN";
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(installer.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return "Windows error " + std::to_string(GetLastError());
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return {};
}

std::string ShellOpen(const std::wstring& target, const std::wstring& workDir)
{
    const auto r = reinterpret_cast<INT_PTR>(ShellExecuteW(g_hwnd, L"open", target.c_str(), nullptr, workDir.empty() ? nullptr : workDir.c_str(), SW_SHOWNORMAL));
    if (r > 32) return {};
    return r == SE_ERR_NOASSOC ? "no program is registered for it (is the store's launcher installed?)" : "Windows error " + std::to_string(r);
}

int RunWindow(const AppArgs& args, const std::filesystem::path& settings)
{
    // An update that an earlier run downloaded and checked is installed now, before the window
    // opens: the installer replaces the files and starts Paradox again. A version is handed over
    // by itself only once, so an install that fails does not repeat at every start.
    if (args.cheatFile.empty() && !args.noUpdate && IsInstalledCopy()) {
        paradox::app::AppSettings s;
        paradox::app::loadAppSettings(paradox::app::appSettingsPath(settings), s);
        const paradox::app::AppVersion current = paradox::app::parseVersion(PARADOX_APP_VERSION);
        const std::filesystem::path dir = paradox::app::updatesDir(settings);
        if (s.autoUpdate && current.valid) {
            if (const std::optional<paradox::app::PendingUpdate> p = paradox::app::pendingUpdate(dir, current)) {
                const paradox::app::AppVersion tried = paradox::app::attemptedUpdate(dir, current);
                if (!tried.valid || paradox::app::compareVersions(p->version, tried) > 0) {
                    paradox::app::markAttempted(dir, p->version);
                    if (StartUpdateInstaller(p->installer, args.minimized || s.startMinimized).empty()) return 0;
                }
            }
        }
    }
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
        const SIZE want = paradox::ui::frame::WindowSizeFor(g_hwnd, MulDiv(paradox::app::kDefaultWidth, static_cast<int>(dpi), 96),
                                                            MulDiv(paradox::app::kDefaultHeight, static_cast<int>(dpi), 96));
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        const RECT& wa = mi.rcWork;
        // On a large screen the window opens larger, in the same proportions: about seven tenths
        // of the work area. The interface then grows with it (core/fit.h).
        const int waW = wa.right - wa.left, waH = wa.bottom - wa.top;
        const float grow = std::max(1.0f, std::min(static_cast<float>(waW) * 0.70f / static_cast<float>(want.cx), static_cast<float>(waH) * 0.78f / static_cast<float>(want.cy)));
        const int w = std::min<int>(static_cast<int>(std::lround(static_cast<float>(want.cx) * grow)), waW);
        const int h = std::min<int>(static_cast<int>(std::lround(static_cast<float>(want.cy) * grow)), waH);
        SetWindowPos(g_hwnd, nullptr, wa.left + (wa.right - wa.left - w) / 2, wa.top + (wa.bottom - wa.top - h) / 2, w, h, SWP_NOZORDER);
    }
    // The app's own title strip and buttons in place of Windows' title bar (kit/frame.h).
    paradox::ui::frame::Apply(g_hwnd);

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
    paradox::app::loadAppSettings(paradox::app::appSettingsPath(settings), early);
    if (args.cheatFile.empty() && early.startWithWindows) SetStartWithWindows(true);   // keep the entry on this exe's current path
    const bool startMin = args.cheatFile.empty() && (args.minimized || early.startMinimized);
    if (startMin && (early.minimizeToTray || early.closeToTray)) {
        TrayAdd();
        if (!g_trayShown) ShowWindow(g_hwnd, SW_SHOWMINNOACTIVE);
    } else {
        ShowWindow(g_hwnd, startMin ? SW_SHOWMINNOACTIVE : SW_SHOWDEFAULT);
        UpdateWindow(g_hwnd);
    }

    // The interface is drawn for the size of the window from the first frame on.
    const bool fitAtStart = args.cheatFile.empty() ? early.fitToWindow : true;
    {
        RECT rc{};
        if (fitAtStart && !IsIconic(g_hwnd) && GetClientRect(g_hwnd, &rc)) g_fitScale = paradox::app::fitScale(rc.right, rc.bottom, g_dpiScale);
    }
    SetupImGui(g_dpiScale * g_fitScale);
    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX11_Init(gfx.device, gfx.context);

    {
        paradox::app::WindowOptions wo;
        wo.settingsRoot = settings;
        wo.hotkeys = args.hotkeys;
        wo.pid = args.pid;
        wo.playTone = PlayTone;
        TrainerWindow app(wo);
        app.setHotkeySounds(early.hotkeySounds);   // the library keeps it in step with Settings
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
            pf.updateOps.get = UpdateGet;
            pf.applyUpdate = [](const std::filesystem::path& installer) { return StartUpdateInstaller(installer, false); };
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
        float fitSeen = g_fitScale;   // the fit scale the window's size asks for, and since when
        auto fitSince = std::chrono::steady_clock::now();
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
                // notifications while hidden. With hotkey sounds on and a game attached the wait
                // is short, so the tone follows the key at once.
                MsgWaitForMultipleObjects(0, nullptr, FALSE, app.wantsSoundTick() ? 30 : 250, QS_ALLINPUT);
                app.soundTick();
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
            app.soundTick();
            if (g_resizeW && g_resizeH) {
                gfx.releaseTarget();
                gfx.swapChain->ResizeBuffers(0, g_resizeW, g_resizeH, DXGI_FORMAT_UNKNOWN, 0);
                g_resizeW = g_resizeH = 0;
                CreateSwapTarget(gfx);
            }
            // Text and controls follow the window's size (Settings > Fit to window). While an edge
            // is being dragged the change waits until the size has rested for a moment, since it
            // rebuilds the fonts.
            {
                RECT rc{};
                GetClientRect(g_hwnd, &rc);
                const bool fitOn = lib ? lib->fitToWindow() : true;
                const float want = fitOn ? paradox::app::fitScale(rc.right, rc.bottom, g_pendingScale > 0.0f ? g_pendingScale : g_dpiScale) : 1.0f;
                const auto now = std::chrono::steady_clock::now();
                if (want != fitSeen) {
                    fitSeen = want;
                    fitSince = now;
                }
                const bool rested = !g_sizing || now - fitSince >= std::chrono::milliseconds(150);
                if (g_pendingScale > 0.0f || (fitSeen != g_fitScale && rested)) {
                    if (g_pendingScale > 0.0f) g_dpiScale = g_pendingScale;
                    g_pendingScale = 0.0f;
                    if (rested) g_fitScale = fitSeen;
                    ImGui_ImplDX11_InvalidateDeviceObjects();
                    paradox::ui::theme::Setup(g_dpiScale * g_fitScale);
                }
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
            const paradox::ui::frame::Action frameAction = paradox::ui::frame::Draw({}, IsZoomed(g_hwnd) != FALSE, GetForegroundWindow() == g_hwnd);
            ImGui::Render();
            const float clear[4] = {0x0B / 255.0f, 0x0F / 255.0f, 0x14 / 255.0f, 1.0f};
            gfx.context->OMSetRenderTargets(1, &gfx.rtv, nullptr);
            gfx.context->ClearRenderTargetView(gfx.rtv, clear);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            gfx.swapChain->Present(1, 0);
            paradox::ui::frame::Perform(g_hwnd, frameAction);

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
            if (lib && lib->takeQuitRequest()) DestroyWindow(g_hwnd);   // an update's installer is waiting for Paradox to close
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
    // --fit: drawn the way a window of this size is (core/fit.h); otherwise at the design size.
    SetupImGui(args.fit ? args.scale * paradox::app::fitScale(static_cast<int>(w), static_cast<int>(h), args.scale) : args.scale);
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
            for (const std::string& id : args.favourites) lib->harnessFavourite(id);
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
        int clickFrame = 0;
        auto renderFrame = [&](bool capture) -> bool {
            io.DeltaTime = 1.0f / 60.0f;
            if (args.mouseX >= 0) io.AddMousePosEvent(args.mouseX * args.scale, args.mouseY * args.scale);
            else io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
            if (args.click && actionsAt) {
                if (clickFrame == 30) io.AddMouseButtonEvent(0, true);
                if (clickFrame == 32) io.AddMouseButtonEvent(0, false);
                if (clickFrame == 40 && !args.typeText.empty()) io.AddInputCharactersUTF8(args.typeText.c_str());
                ++clickFrame;
            }
            ImGui_ImplDX11_NewFrame();
            ImGui::NewFrame();
            if (lib) lib->hideBrand(args.splashAt >= 0 && args.splashAt < paradox::app::Splash::kLength);
            if (lib) lib->draw();
            else app.draw();
            if (args.splashAt >= 0 && lib) splash.drawAt(args.splashAt, lib->splashSteps());
            paradox::ui::frame::Draw({}, false, true);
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
                for (const std::string& id : args.folds) app.harnessFold(id);
                for (const std::string& id : args.pins) {   // one a frame, as clicks are
                    app.harnessPin(id);
                    renderFrame(false);
                }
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
    // The identity the installer's shortcuts carry (installer/src/install.h): a Paradox pinned to Start
    // or to the taskbar is then this window's button, not a second one beside it.
    SetCurrentProcessExplicitAppUserModelID(L"TheFarawayDev.Paradox");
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
    if (args.checkUpdate) {
        // Asks the release list and says what it found; nothing is downloaded or installed.
        paradox::app::UpdateOps ops;
        ops.get = UpdateGet;
        const paradox::app::AppVersion current = paradox::app::parseVersion(PARADOX_APP_VERSION);
        const paradox::app::UpdateStatus s = paradox::app::runUpdate(current, paradox::app::updatesDir(settings), ops, false);
        using paradox::app::UpdateStep;
        const std::string mine = "Paradox " + paradox::app::versionText(current);
        if (s.step == UpdateStep::UpToDate) Report(mine + " is up to date");
        else if (s.step == UpdateStep::Available || s.step == UpdateStep::Ready) Report(mine + ": Paradox " + paradox::app::versionText(s.latest) + " is out");
        else Report(mine + ": the check failed: " + s.message);
        CoUninitialize();
        return s.step == UpdateStep::UpToDate ? 0 : s.step == UpdateStep::Failed ? 1 : 3;
    }
    const int rc = args.screenshot.empty() ? RunWindow(args, settings) : RunScreenshot(args, settings);
    CoUninitialize();
    return rc;
}
