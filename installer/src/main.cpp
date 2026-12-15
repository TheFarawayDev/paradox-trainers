// Paradox-Setup.exe and Uninstall.exe: one program. With the app's files embedded (resource 100)
// it installs them; without them it is the uninstaller that the installer puts next to the app.
//
//   Paradox-Setup.exe                      the install window
//   Paradox-Setup.exe /S [/D=<folder>]     install without a window (exit 0 done, 1 failed, 2 a
//                                          file is in use); /DESKTOP adds the desktop shortcut,
//                                          /NOSTARTMENU leaves the Start menu one out
//   Paradox-Setup.exe /UPDATE /WAITPID=<pid> /D=<folder> [/MIN] [/S]
//                                          what the app runs to update itself: a small window
//                                          that waits for that Paradox to close, installs,
//                                          leaves the shortcuts as they are and starts Paradox
//                                          again. /MIN (Paradox was started minimized) or /S:
//                                          the same without a window
//   Uninstall.exe [/S]                     remove Paradox (settings in %APPDATA%\Paradox stay). It
//                                          hands over to a copy of itself in %TEMP% and ends, so
//                                          the removal finishes a moment after it returns
//   ... /NOREGISTER                        files only: no shortcuts, no entry in installed apps
//   ... /SELFTEST                          with /NOREGISTER and /D=: opens the real window, presses
//                                          its main button by itself and closes when the work is
//                                          done (exit 0) or failed (exit 1); a check of the window
//   ... --screenshot out.png --state <s>   render harness: draws one screen offscreen (WARP) and
//                                          saves a PNG; s is welcome, update, working, done,
//                                          failed, inuse, remove, removed, updating, updated
//                                          or updatefailed
//
// It installs for the current Windows account and never asks for administrator rights. The window
// is drawn with the app's own kit, so it looks like the app.
#include <windows.h>

#include <d3d11.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "install.h"
#include "kit/frame.h"
#include "kit/gfx.h"
#include "kit/kit.h"
#include "pack.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {

namespace fs = std::filesystem;
namespace w = paradox::ui::w;
namespace th = paradox::ui::theme;
using namespace paradox::setup;
using namespace paradox::ui::gfx;

constexpr int kWidth = 560, kHeight = 484;   // logical px of the client area
constexpr int kUpdateHeight = 308;           // ... of the window an update shows
const ImVec4 kWhite(1.0f, 1.0f, 1.0f, 1.0f);

enum class Step { Welcome, Working, Done, Failed, ConfirmRemove, Removed, Updated };

struct Args {
    bool silent = false, uninstall = false, noRegister = false, desktop = false, noStartMenu = false, selfTest = false;
    bool update = false, minimized = false;   // /UPDATE, /MIN
    fs::path dir;          // /D=
    fs::path from;         // /FROM=: the install to remove (the uninstaller's copy in %TEMP% gets it)
    DWORD waitPid = 0;     // /WAITPID=: the program that started this one (the uninstaller, or the app for an update); it must be gone first
    std::wstring screenshot, state;
    float scale = 1.0f;
};

struct Ui {
    bool uninstall = false;
    Step step = Step::Welcome;
    std::wstring version;             // the version this installer holds
    std::wstring installedVersion;    // the one already on the PC, if any
    fs::path dir;
    bool startMenu = true, desktop = false;
    Places places;
    std::vector<PackFile> files;

    std::thread worker;
    std::atomic<bool> working{false};
    std::atomic<float> progress{0.0f};
    std::mutex lock;
    std::string file;                 // being written (under lock)
    Outcome outcome;                  // of the last run (under lock until 'working' is false)

    // An update the app asked for (/UPDATE): the window runs by itself.
    bool update = false;
    DWORD waitPid = 0;                // the Paradox that is closing
    std::atomic<bool> waiting{false}; // still waiting for it to close
    double updatedAt = -1.0;          // ImGui time at which the update was done

    bool wantClose = false, wantPick = false, wantLaunch = false;
    bool harness = false;
    bool selfTest = false;            // /SELFTEST: the window runs itself
    int frames = 0;
};

Args ParseArgs()
{
    Args a;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; ++i) {
        const std::wstring s = argv[i];
        std::wstring up = s;
        for (wchar_t& c : up) c = static_cast<wchar_t>(towupper(c));
        if (up == L"/S") a.silent = true;
        else if (up == L"/UNINSTALL") a.uninstall = true;
        else if (up == L"/UPDATE") a.update = true;
        else if (up == L"/MIN") a.minimized = true;
        else if (up == L"/NOREGISTER") a.noRegister = true;
        else if (up == L"/DESKTOP") a.desktop = true;
        else if (up == L"/NOSTARTMENU") a.noStartMenu = true;
        else if (up == L"/SELFTEST") a.selfTest = true;
        else if (up.rfind(L"/D=", 0) == 0) a.dir = s.substr(3);
        else if (up.rfind(L"/FROM=", 0) == 0) a.from = s.substr(6);
        else if (up.rfind(L"/WAITPID=", 0) == 0) a.waitPid = static_cast<DWORD>(_wtoi(s.c_str() + 9));
        else if (s == L"--screenshot" && i + 1 < argc) a.screenshot = argv[++i];
        else if (s == L"--state" && i + 1 < argc) a.state = argv[++i];
        else if (s == L"--scale" && i + 1 < argc) a.scale = std::clamp(static_cast<float>(_wtof(argv[++i])), 0.5f, 4.0f);
    }
    if (argv) LocalFree(argv);
    if (a.update && a.minimized) a.silent = true;   // Paradox was started minimized: no window in the user's way
    return a;
}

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

fs::path SelfPath()
{
    wchar_t exe[MAX_PATH * 4];
    const DWORD n = GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
    return fs::path(std::wstring(exe, n));
}

// The app's files, when this exe carries them.
bool LoadPayload(std::vector<PackFile>& files, std::string& err)
{
    const HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(100), RT_RCDATA);
    if (!res) return false;
    const HGLOBAL mem = LoadResource(nullptr, res);
    const DWORD size = SizeofResource(nullptr, res);
    const void* data = mem ? LockResource(mem) : nullptr;
    if (!data || size == 0) return false;
    if (!ReadPack(static_cast<const uint8_t*>(data), size, files, err)) files.clear();
    return true;
}

// ============================================================================ the work
Outcome DoWork(Ui& ui)
{
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);   // shortcuts are made with COM
    Outcome out;
    if (ui.uninstall) {
        out = Uninstall(ui.dir, ui.places);
    } else {
        InstallOptions o;
        o.dir = ui.dir;
        o.version = ui.version;
        o.startMenu = ui.startMenu;
        o.desktop = ui.desktop;
        out = Install(ui.files, o, ui.places, [&ui](uint64_t done, uint64_t total, const std::string& path) {
            ui.progress = total ? static_cast<float>(static_cast<double>(done) / static_cast<double>(total)) : 1.0f;
            const std::lock_guard<std::mutex> g(ui.lock);
            ui.file = path;
        });
    }
    CoUninitialize();
    return out;
}

void RunWork(Ui& ui)
{
    const Outcome out = DoWork(ui);
    {
        const std::lock_guard<std::mutex> g(ui.lock);
        ui.outcome = out;
    }
    ui.working = false;
}

// An update: Paradox is closing and its files cannot be replaced before it has gone; a file can
// also stay locked for a moment after its program has ended, so a busy file is tried again.
void RunUpdateWork(Ui& ui, DWORD waitPid)
{
    if (waitPid != 0) {
        ui.waiting = true;
        if (const HANDLE app = OpenProcess(SYNCHRONIZE, FALSE, waitPid)) {
            WaitForSingleObject(app, 30000);
            CloseHandle(app);
        }
        ui.waiting = false;
    }
    Outcome out;
    for (int attempt = 0; attempt < 10; ++attempt) {
        if (attempt > 0) Sleep(500);
        out = DoWork(ui);
        if (!out.inUse) break;
    }
    {
        const std::lock_guard<std::mutex> g(ui.lock);
        ui.outcome = out;
    }
    ui.working = false;
}

// Paradox again after an update: the new version, or the old one when nothing could be replaced.
void StartParadox(const Ui& ui, bool updated, bool minimized)
{
    const fs::path exe = ui.dir / kAppExe;
    std::error_code ec;
    if (!fs::exists(exe, ec)) return;
    std::wstring params;
    if (updated) params += L"--updated";
    if (minimized) params += params.empty() ? L"--minimized" : L" --minimized";
    ShellExecuteW(nullptr, L"open", exe.c_str(), params.empty() ? nullptr : params.c_str(), ui.dir.c_str(), SW_SHOWNORMAL);
}

void StartWork(Ui& ui)
{
    if (ui.worker.joinable()) ui.worker.join();
    ui.progress = 0.0f;
    ui.working = true;
    ui.step = Step::Working;
    if (ui.update) {
        const DWORD pid = ui.waitPid;
        ui.waitPid = 0;   // a second try has nothing left to wait for
        ui.worker = std::thread([&ui, pid] { RunUpdateWork(ui, pid); });
        return;
    }
    ui.worker = std::thread([&ui] { RunWork(ui); });
}

std::optional<fs::path> PickFolder(HWND owner)
{
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return std::nullopt;
    DWORD options = 0;
    dlg->GetOptions(&options);
    dlg->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    dlg->SetTitle(L"Choose where to install Paradox");
    std::optional<fs::path> out;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                out = fs::path(path);
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    dlg->Release();
    return out;
}

// ============================================================================ drawing
// Wrapped text at 'pos'; returns its height.
float Para(ImDrawList* dl, ImFont* f, ImVec2 pos, float width, ImVec4 color, const std::string& text)
{
    const float px = w::FontPx(f);
    dl->AddText(f, px, pos, w::Col(color), text.c_str(), nullptr, width);
    return f->CalcTextSizeA(px, FLT_MAX, width, text.c_str()).y;
}

void Draw(Ui& ui)
{
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::Begin("##setup", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus |
                     ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar(3);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const w::Shell sh = w::ShellFor(vp->Pos, vp->Size, false);
    w::ShellBackdrop(dl, vp->Pos, ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y), sh);
    w::ShellPanel(dl, sh.mainA, sh.mainB);

    // The brand, where the app has it.
    w::BrandMarkAt(dl, sh.markPos, sh.markSize);
    dl->AddText(th::F().brand, w::FontPx(th::F().brand), sh.namePos, w::Col(th::Text()), "Paradox");
    {
        const std::string v = "v" + Narrow(ui.version);
        ImFont* sf = th::F().smallText;
        dl->AddText(sf, w::FontPx(sf), ImVec2(sh.mainB.x - w::Px(28) - w::TextW(sf, v.c_str()), std::floor(sh.mainA.y + (sh.brandH - w::FontPx(sf)) * 0.5f)),
                    w::Col(th::TextDim()), v.c_str());
    }
    w::FadeLine(dl, sh.mainA.x, sh.mainB.x, sh.mainA.y + sh.brandH - 0.5f, w::Col(w::Alpha(kWhite, 0.07f)));

    const float pad = w::Px(28);
    const float x0 = sh.mainA.x + pad, x1 = sh.mainB.x - pad, width = x1 - x0;
    float y = sh.mainA.y + sh.brandH + w::Px(28);
    const float btnH = w::Px(36), btnY = sh.mainB.y - pad - btnH;

    // The worker's result moves the window on.
    if (ui.step == Step::Working && !ui.working && !ui.harness) {
        if (ui.worker.joinable()) ui.worker.join();
        const std::lock_guard<std::mutex> g(ui.lock);
        ui.step = !ui.outcome.ok ? Step::Failed : ui.uninstall ? Step::Removed : ui.update ? Step::Updated : Step::Done;
        if (ui.step == Step::Updated) ui.updatedAt = ImGui::GetTime();
    }

    std::string title, sub;
    Outcome outcome;
    {
        const std::lock_guard<std::mutex> g(ui.lock);
        outcome = ui.outcome;
    }
    const std::string dirText = Narrow(ui.dir.wstring());
    switch (ui.step) {
    case Step::Welcome:
        if (ui.installedVersion.empty()) {
            title = "Install Paradox";
            sub = "Free trainers for the PC games you own. It installs for your Windows account, so it needs no administrator rights.";
        } else if (ui.installedVersion == ui.version) {
            title = "Install Paradox again";
            sub = "Version " + Narrow(ui.version) + " is already on this PC. Installing again puts its files back; your settings and keys stay.";
        } else {
            title = "Update Paradox";
            sub = "Version " + Narrow(ui.installedVersion) + " is on this PC. This puts version " + Narrow(ui.version) + " in its place; your settings and keys stay.";
        }
        break;
    case Step::Working:
        if (ui.update) {
            title = "Updating Paradox";
            sub = ui.waiting ? "Waiting for Paradox to close. It opens again by itself when the update is done."
                             : "Putting version " + Narrow(ui.version) + " in place. Paradox opens again by itself when it is done.";
            break;
        }
        title = ui.uninstall ? "Removing Paradox" : "Installing Paradox";
        sub = ui.uninstall ? "Taking its files off this PC." : "Copying its files to this PC.";
        break;
    case Step::Updated:
        title = "Paradox is up to date";
        sub = "Version " + Narrow(ui.version) + " is installed. Opening Paradox.";
        break;
    case Step::Done:
        title = "Paradox is installed";
        sub = ui.startMenu ? "It is in your Start menu. Right-click it there to pin it to Start or the taskbar." : "Open it and it finds the games on this PC.";
        break;
    case Step::Failed:
        title = outcome.inUse ? "Paradox is still open" : ui.uninstall ? "Paradox was not removed" : ui.update ? "Paradox was not updated" : "Paradox was not installed";
        sub = Narrow(outcome.message);
        if (ui.update && !outcome.inUse) sub += " The version you have still works.";
        break;
    case Step::ConfirmRemove:
        title = "Remove Paradox";
        sub = "This takes Paradox off this PC. Your settings and saved keys stay, in case you install it again.";
        break;
    case Step::Removed:
        title = "Paradox is removed";
        sub = "Its files, shortcuts and its entry in Windows' installed apps are gone. Your settings are still on this PC.";
        break;
    }

    ImFont* hf = th::F().hero;
    dl->AddText(hf, w::FontPx(hf), ImVec2(x0, y), w::Col(th::Text()), title.c_str());
    y += w::FontPx(hf) + w::Px(12);
    y += Para(dl, th::F().body, ImVec2(x0, y), width, th::TextMuted(), sub) + w::Px(24);

    ImFont* sf = th::F().smallText;
    ImFont* bf = th::F().body;
    if (ui.step == Step::Welcome || ui.step == Step::ConfirmRemove) {
        // Where it goes (or is).
        const char* label = ui.step == Step::Welcome ? "Install to" : "Installed in";
        dl->AddText(sf, w::FontPx(sf), ImVec2(x0, y), w::Col(th::TextDim()), label);
        y += w::FontPx(sf) + w::Px(8);
        const bool canChange = ui.step == Step::Welcome && ui.installedVersion.empty();
        const float changeW = canChange ? w::ButtonW("Change") : 0.0f;
        const float fieldW = width - (canChange ? changeW + w::Px(8) : 0.0f);
        const ImVec2 fa(x0, y), fb(x0 + fieldW, y + w::ControlH());
        w::InsetField(dl, fa, fb, w::Radius());
        const std::string shown = w::MiddleEllipsis(bf, dirText.c_str(), fieldW - w::Px(24));
        dl->AddText(bf, w::FontPx(bf), ImVec2(fa.x + w::Px(12), std::floor(fa.y + (w::ControlH() - w::FontPx(bf)) * 0.5f)), w::Col(th::Text()), shown.c_str());
        if (ImGui::IsMouseHoveringRect(fa, fb) && shown != dirText) w::Tooltip(dirText.c_str());
        if (canChange) {
            ImGui::SetCursorScreenPos(ImVec2(x1 - changeW, y));
            if (w::Button("Change")) ui.wantPick = true;
        }
        y += w::ControlH() + w::Px(20);
    }
    if (ui.step == Step::Welcome) {
        struct Row {
            const char* id;
            const char* label;
            bool* on;
        };
        const Row rows[] = {{"##startmenu", "Start menu shortcut", &ui.startMenu}, {"##desktop", "Desktop shortcut", &ui.desktop}};
        for (const Row& r : rows) {
            ImGui::SetCursorScreenPos(ImVec2(x0, y));
            if (w::Toggle(r.id, *r.on)) *r.on = !*r.on;
            dl->AddText(bf, w::FontPx(bf), ImVec2(x0 + w::ToggleW() + w::Px(12), std::floor(y + (w::ControlH() - w::FontPx(bf)) * 0.5f)), w::Col(th::Text()), r.label);
            y += w::ControlH() + w::Px(8);
        }
    }
    if (ui.step == Step::Working) {
        const float p = std::clamp(ui.progress.load(), 0.0f, 1.0f);
        const float barH = w::Px(8);
        const ImVec2 ta(x0, y), tb(x1, y + barH);
        w::InsetField(dl, ta, tb, barH * 0.5f);
        if (p > 0.0f) dl->AddRectFilled(ta, ImVec2(std::max(ta.x + barH, ta.x + width * p), tb.y), w::Col(th::AccentFill()), barH * 0.5f);
        y += barH + w::Px(12);
        std::string file;
        {
            const std::lock_guard<std::mutex> g(ui.lock);
            file = ui.file;
        }
        char pct[16];
        snprintf(pct, sizeof(pct), "%d%%", static_cast<int>(std::lround(p * 100.0f)));
        const float pw = w::TextW(sf, pct);
        dl->AddText(sf, w::FontPx(sf), ImVec2(x1 - pw, y), w::Col(th::TextMuted()), pct);
        if (!ui.uninstall && !ui.update && !file.empty()) w::DrawTextFit(dl, sf, ImVec2(x0, y), th::TextDim(), file.c_str(), width - pw - w::Px(16));
    }
    if (ui.step == Step::Updated) {
        // The bar stays, full, so the window does not jump when the work ends.
        const float barH = w::Px(8);
        dl->AddRectFilled(ImVec2(x0, y), ImVec2(x1, y + barH), w::Col(th::Good()), barH * 0.5f);
    }
    if (ui.step == Step::Done || ui.step == Step::Removed) {
        const float r = w::Px(4);
        w::StatusDot(dl, ImVec2(x0 + r, y + w::FontPx(bf) * 0.5f), th::Good(), 4.0f);
        const std::string where = ui.step == Step::Done ? "In " + dirText : "Removed from " + dirText;
        w::DrawTextFit(dl, bf, ImVec2(x0 + w::Px(20), y), th::TextMuted(), where.c_str(), width - w::Px(20));
    }

    // The actions, bottom right; the main one last. An update shows none while it runs.
    const bool quiet = ui.update && (ui.step == Step::Working || ui.step == Step::Updated);
    if (!quiet) w::FadeLine(dl, x0, x1, btnY - w::Px(20) + 0.5f, w::Col(w::Alpha(kWhite, 0.07f)));
    struct Action {
        const char* label;
        w::ButtonKind kind;
        int id;
    };
    std::vector<Action> actions;
    switch (ui.step) {
    case Step::Welcome:
        actions = {{"Cancel", w::ButtonKind::Secondary, 0}, {ui.installedVersion.empty() ? "Install" : ui.installedVersion == ui.version ? "Install again" : "Update", w::ButtonKind::Primary, 1}};
        break;
    case Step::Working: break;
    case Step::Done: actions = {{"Close", w::ButtonKind::Secondary, 0}, {"Open Paradox", w::ButtonKind::Primary, 2}}; break;
    case Step::Failed:
        if (ui.update) actions = {{"Open Paradox", w::ButtonKind::Secondary, 2}, {"Try again", w::ButtonKind::Primary, 1}};
        else actions = {{"Close", w::ButtonKind::Secondary, 0}, {"Try again", w::ButtonKind::Primary, 1}};
        break;
    case Step::Updated: break;
    case Step::ConfirmRemove: actions = {{"Cancel", w::ButtonKind::Secondary, 0}, {"Remove", w::ButtonKind::Danger, 1}}; break;
    case Step::Removed: actions = {{"Close", w::ButtonKind::Primary, 0}}; break;
    }
    float bx = x1;
    for (size_t i = actions.size(); i-- > 0;) {
        const Action& a = actions[i];
        const float bw = std::max(w::Px(112), w::ButtonW(a.label) + w::Px(16));
        bx -= bw;
        ImGui::SetCursorScreenPos(ImVec2(bx, btnY));
        if (w::Button(a.label, a.kind, ImVec2(bw, btnH))) {
            if (a.id == 0) ui.wantClose = true;
            else if (a.id == 1) StartWork(ui);
            else if (a.id == 2) ui.wantLaunch = ui.wantClose = true;
        }
        bx -= w::Px(8);
    }
    if (ui.step == Step::Welcome) {
        const char* note = "By thefarawaydev";
        dl->AddText(sf, w::FontPx(sf), ImVec2(x0, std::floor(btnY + (btnH - w::FontPx(sf)) * 0.5f)), w::Col(th::TextDim()), note);
    }
    ImGui::End();
}

void SetupImGui(float scale)
{
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    paradox::ui::theme::Setup(scale);
    paradox::ui::frame::Enable();   // room for the title strip in the shell
}

void Clear(Gfx& gfx)
{
    const float clear[4] = {0x0B / 255.0f, 0x0F / 255.0f, 0x14 / 255.0f, 1.0f};
    gfx.context->OMSetRenderTargets(1, &gfx.rtv, nullptr);
    gfx.context->ClearRenderTargetView(gfx.rtv, clear);
}

// ============================================================================ the render harness
int RunScreenshot(const Args& args, Ui& ui)
{
    const int height = args.state.rfind(L"updat", 0) == 0 && args.state != L"update" ? kUpdateHeight : kHeight;
    const UINT pw = static_cast<UINT>(std::lround(kWidth * args.scale)), ph = static_cast<UINT>(std::lround(height * args.scale));
    Gfx gfx;
    if (!CreateDevice(gfx, nullptr, true) || !CreateOffscreenTarget(gfx, pw, ph)) {
        Report("error: cannot create a WARP Direct3D 11 device");
        return 2;
    }
    SetupImGui(args.scale);
    ImGui_ImplDX11_Init(gfx.device, gfx.context);
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(pw), static_cast<float>(ph));
    io.BackendPlatformName = "paradox_setup_offscreen";

    // Made-up state for the picture; nothing is installed or removed.
    ui.harness = true;
    ui.dir = L"C:\\Users\\you\\AppData\\Local\\Programs\\Paradox";
    const std::wstring s = args.state;
    if (s == L"update") {
        ui.installedVersion = L"0.0.9";
    } else if (s == L"working") {
        ui.step = Step::Working;
        ui.progress = 0.62f;
        ui.file = "games/catalog.json";
    } else if (s == L"done") {
        ui.step = Step::Done;
    } else if (s == L"failed") {
        ui.step = Step::Failed;
        ui.outcome.message = L"Could not write C:\\Users\\you\\AppData\\Local\\Programs\\Paradox\\Paradox.exe (Windows error 112).";
    } else if (s == L"inuse") {
        ui.step = Step::Failed;
        ui.outcome.inUse = true;
        ui.outcome.message = L"Paradox.exe is in use. Quit Paradox, also from its icon next to the clock, and close any game that has its trainer loaded. Then try again.";
    } else if (s == L"updating") {
        ui.update = true;
        ui.step = Step::Working;
        ui.progress = 0.62f;
        ui.file = "games/catalog.json";
    } else if (s == L"updated") {
        ui.update = true;
        ui.step = Step::Updated;
    } else if (s == L"updatefailed") {
        ui.update = true;
        ui.step = Step::Failed;
        ui.outcome.message = L"Could not write C:\\Users\\you\\AppData\\Local\\Programs\\Paradox\\Paradox.exe (Windows error 112).";
    } else if (s == L"remove") {
        ui.uninstall = true;
        ui.step = Step::ConfirmRemove;
    } else if (s == L"removed") {
        ui.uninstall = true;
        ui.step = Step::Removed;
    }
    w::PinMotion(8.0);
    for (int i = 0; i < 4; ++i) {
        io.DeltaTime = 1.0f / 60.0f;
        io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
        ImGui_ImplDX11_NewFrame();
        ImGui::NewFrame();
        Draw(ui);
        paradox::ui::frame::Draw({true, false}, false, true);
        ImGui::Render();
        Clear(gfx);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    }
    std::string err;
    const bool ok = SaveOffscreen(gfx, args.screenshot, err);
    if (ok) Report("wrote " + Narrow(args.screenshot));
    else Report("error: " + err);
    ImGui_ImplDX11_Shutdown();
    ImGui::DestroyContext();
    gfx.release();
    return ok ? 0 : 3;
}

// ============================================================================ the window
HWND g_hwnd = nullptr;
Ui* g_ui = nullptr;
UINT g_resizeW = 0, g_resizeH = 0;

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return 1;
    if (LRESULT framed = 0; paradox::ui::frame::HandleMessage(hwnd, msg, wp, lp, &framed)) return framed;
    switch (msg) {
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) {
            g_resizeW = LOWORD(lp);
            g_resizeH = HIWORD(lp);
        }
        return 0;
    case WM_DPICHANGED: {
        const RECT* r = reinterpret_cast<const RECT*>(lp);
        SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_CLOSE:
        if (g_ui && g_ui->working) return 0;   // not in the middle of copying
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default: break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int RunWindow(Ui& ui)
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
    wc.lpszClassName = L"ParadoxSetupWindow";
    RegisterClassExW(&wc);
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    const int height = ui.update ? kUpdateHeight : kHeight;
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, ui.uninstall ? L"Remove Paradox" : ui.update ? L"Updating Paradox" : L"Paradox Setup", style, CW_USEDEFAULT, CW_USEDEFAULT, kWidth, height, nullptr, nullptr,
                             inst, nullptr);
    if (!g_hwnd) return 1;
    g_ui = &ui;
    const UINT dpi = GetDpiForWindow(g_hwnd);
    const float scale = dpi / 96.0f;
    {
        const SIZE want = paradox::ui::frame::WindowSizeFor(g_hwnd, MulDiv(kWidth, static_cast<int>(dpi), 96), MulDiv(height, static_cast<int>(dpi), 96));
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        const RECT& wa = mi.rcWork;
        const int ww = want.cx, wh = want.cy;
        SetWindowPos(g_hwnd, nullptr, wa.left + (wa.right - wa.left - ww) / 2, wa.top + (wa.bottom - wa.top - wh) / 2, ww, wh, SWP_NOZORDER);
    }
    paradox::ui::frame::Apply(g_hwnd);

    Gfx gfx;
    if (!CreateDevice(gfx, g_hwnd, false) && !CreateDevice(gfx, g_hwnd, true)) {
        MessageBoxW(g_hwnd, L"Direct3D 11 could not be started.", L"Paradox Setup", MB_ICONERROR);
        return 1;
    }
    CreateSwapTarget(gfx);
    ShowWindow(g_hwnd, SW_SHOWDEFAULT);
    UpdateWindow(g_hwnd);
    SetupImGui(scale);
    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX11_Init(gfx.device, gfx.context);

    if (ui.update) StartWork(ui);   // an update starts by itself

    bool running = true;
    while (running) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) running = false;
        }
        if (!running) break;
        if (g_resizeW != 0 && g_resizeH != 0) {
            gfx.releaseTarget();
            gfx.swapChain->ResizeBuffers(0, g_resizeW, g_resizeH, DXGI_FORMAT_UNKNOWN, 0);
            g_resizeW = g_resizeH = 0;
            CreateSwapTarget(gfx);
        }
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        w::AdvanceMotion(ImGui::GetIO().DeltaTime, true);
        Draw(ui);
        const paradox::ui::frame::Action frameAction = paradox::ui::frame::Draw({true, false}, false, GetForegroundWindow() == g_hwnd);
        ImGui::Render();
        Clear(gfx);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        gfx.swapChain->Present(1, 0);
        paradox::ui::frame::Perform(g_hwnd, frameAction);

        if (ui.wantPick) {
            ui.wantPick = false;
            if (const auto picked = PickFolder(g_hwnd)) ui.dir = DirForPick(*picked);
        }
        if (ui.selfTest) {
            // A few frames of each screen, then on: start the work, and close once it has ended.
            ++ui.frames;
            if ((ui.step == Step::Welcome || ui.step == Step::ConfirmRemove) && ui.frames > 20) StartWork(ui);
            else if ((ui.step == Step::Done || ui.step == Step::Removed || ui.step == Step::Failed) && ui.frames > 60) ui.wantClose = true;
        }
        // After an update the window stays for a moment, so the result can be read, and then
        // makes way for Paradox.
        if (ui.step == Step::Updated && !ui.wantClose && ImGui::GetTime() - ui.updatedAt > 1.2) ui.wantLaunch = ui.wantClose = true;
        if (ui.wantClose && !ui.working) DestroyWindow(g_hwnd);
    }
    if (ui.worker.joinable()) ui.worker.join();
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    gfx.release();
    g_ui = nullptr;
    return 0;
}

// The uninstaller cannot delete its own file while it runs from the install folder, so it copies
// itself to %TEMP%, starts that copy and ends; the copy waits for it to be gone and does the work.
// Returns 0, or -1 when the copy could not be started.
int RunFromCopy(const fs::path& self, const fs::path& dir, const Args& args)
{
    std::error_code ec;
    const fs::path folder = fs::temp_directory_path(ec) / L"ParadoxUninstall";
    fs::create_directories(folder, ec);
    const fs::path copy = folder / kUninstallExe;
    if (!CopyFileW(self.c_str(), copy.c_str(), FALSE)) return -1;
    std::wstring cmd = L"\"" + copy.wstring() + L"\" /UNINSTALL \"/FROM=" + dir.wstring() + L"\" /WAITPID=" + std::to_wstring(GetCurrentProcessId());
    if (args.silent) cmd += L" /S";
    if (args.noRegister) cmd += L" /NOREGISTER";
    if (args.selfTest) cmd += L" /SELFTEST";
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(copy.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, folder.c_str(), &si, &pi)) return -1;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
}

bool Inside(const fs::path& file, const fs::path& dir)
{
    std::wstring f = file.lexically_normal().wstring(), d = dir.lexically_normal().wstring();
    for (wchar_t& c : f) c = static_cast<wchar_t>(towlower(c));
    for (wchar_t& c : d) c = static_cast<wchar_t>(towlower(c));
    if (!d.empty() && d.back() != L'\\') d += L'\\';
    return f.rfind(d, 0) == 0;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);   // the manifest says the same
    const Args args = ParseArgs();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    Ui ui;
    ui.version = paradox::setup::Widen(PARADOX_APP_VERSION);
    std::string payloadError;
    const bool hasPayload = LoadPayload(ui.files, payloadError);
    ui.uninstall = args.uninstall || !hasPayload;
    ui.places = args.noRegister ? Places{} : RealPlaces();
    ui.startMenu = !args.noStartMenu;
    ui.desktop = args.desktop;

    int rc = 0;
    if (!args.screenshot.empty()) {
        rc = RunScreenshot(args, ui);
        CoUninitialize();
        return rc;
    }

    const fs::path self = SelfPath();
    const std::optional<Installed> installed = FindInstalled(RealPlaces());
    if (ui.uninstall) {
        // Which install: the one named by the copy's caller, the one this file sits in, or the
        // one Windows has on its list.
        if (!args.from.empty()) ui.dir = args.from;
        else if (HasInstall(self.parent_path())) ui.dir = self.parent_path();
        else if (installed) ui.dir = installed->dir;
        if (ui.dir.empty() || !HasInstall(ui.dir)) {
            if (args.silent) Report("error: Paradox is not installed");
            else MessageBoxW(nullptr, L"Paradox is not installed on this PC.", L"Remove Paradox", MB_ICONINFORMATION);
            CoUninitialize();
            return 1;
        }
        if (Inside(self, ui.dir)) {
            rc = RunFromCopy(self, ui.dir, args);
            if (rc == -1) {
                if (args.silent) Report("error: the uninstaller could not copy itself to the temporary folder");
                else MessageBoxW(nullptr, L"The uninstaller could not copy itself to your temporary folder.", L"Remove Paradox", MB_ICONERROR);
                rc = 1;
            }
            CoUninitialize();
            return rc;
        }
        if (args.waitPid != 0) {
            // The uninstaller in the install folder started this copy and is ending; its file
            // cannot be removed before it has.
            if (const HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, args.waitPid)) {
                WaitForSingleObject(parent, 15000);
                CloseHandle(parent);
            }
        }
        ui.step = Step::ConfirmRemove;
    } else {
        if (ui.files.empty()) {
            const std::wstring text = paradox::setup::Widen(payloadError.empty() ? "the installer's files are missing" : payloadError);
            if (args.silent) Report("error: " + Narrow(text));
            else MessageBoxW(nullptr, (L"This installer cannot run: " + text + L".").c_str(), L"Paradox Setup", MB_ICONERROR);
            CoUninitialize();
            return 1;
        }
        if (!args.dir.empty()) {
            ui.dir = args.dir;
        } else if (installed && !args.noRegister) {
            ui.dir = installed->dir;
            ui.installedVersion = installed->version;
        } else {
            ui.dir = DefaultDir();
        }
    }

    const bool update = args.update && !ui.uninstall;
    if (update) {
        ui.update = true;
        ui.waitPid = args.waitPid;
        // An update changes the copy it is pointed at and nothing else: a copy Windows does not
        // list as installed stays unlisted, and the shortcuts stay the way the user has them.
        std::error_code ec;
        if (!installed || !fs::equivalent(installed->dir, ui.dir, ec)) ui.places = Places{};
        ui.startMenu = !ui.places.startMenu.empty() && fs::exists(ui.places.startMenu / kShortcutName, ec);
        ui.desktop = !ui.places.desktop.empty() && fs::exists(ui.places.desktop / kShortcutName, ec);
    }
    if (args.silent) {
        ui.working = true;
        if (update) RunUpdateWork(ui, args.waitPid);
        else RunWork(ui);
        rc = ui.outcome.ok ? 0 : ui.outcome.inUse ? 2 : 1;
        if (!ui.outcome.ok) Report("error: " + Narrow(ui.outcome.message));
        if (update) StartParadox(ui, ui.outcome.ok, args.minimized);   // it comes back either way
    } else if (update) {
        rc = RunWindow(ui);
        const bool ok = ui.step == Step::Updated;
        if (ui.wantLaunch) StartParadox(ui, ok, false);
        if (rc == 0 && !ok) rc = ui.outcome.inUse ? 2 : 1;
    } else {
        ui.selfTest = args.selfTest && args.noRegister && (!args.dir.empty() || !args.from.empty());
        rc = RunWindow(ui);
        if (ui.selfTest) rc = ui.step == Step::Done || ui.step == Step::Removed ? 0 : 1;
        if (ui.wantLaunch) {
            const fs::path exe = ui.dir / kAppExe;
            ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr, ui.dir.c_str(), SW_SHOWNORMAL);
        }
    }
    // The copy in %TEMP% goes at the next restart when Windows allows that; else it stays there.
    if (ui.uninstall && !args.from.empty()) MoveFileExW(self.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
    CoUninitialize();
    return rc;
}
