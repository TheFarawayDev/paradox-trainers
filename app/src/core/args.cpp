#include "core/args.h"

#include <windows.h>

#include <cstdlib>
#include <cwchar>

namespace paradox::app {
namespace {

std::string narrow(const std::wstring& w)
{
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

bool parseInt(const std::wstring& s, long long lo, long long hi, long long& out)
{
    if (s.empty()) return false;
    wchar_t* end = nullptr;
    const long long v = std::wcstoll(s.c_str(), &end, 10);
    if (!end || *end != L'\0' || v < lo || v > hi) return false;
    out = v;
    return true;
}

bool parseNumber(const std::wstring& s, double& out)
{
    if (s.empty()) return false;
    wchar_t* end = nullptr;
    out = std::wcstod(s.c_str(), &end);
    return end && *end == L'\0';
}

bool parsePair(const std::wstring& s, wchar_t sep, double& a, double& b)
{
    const size_t p = s.find(sep);
    if (p == std::wstring::npos) return false;
    wchar_t* e1 = nullptr;
    wchar_t* e2 = nullptr;
    const std::wstring sa = s.substr(0, p), sb = s.substr(p + 1);
    a = std::wcstod(sa.c_str(), &e1);
    b = std::wcstod(sb.c_str(), &e2);
    return !sa.empty() && !sb.empty() && e1 && *e1 == L'\0' && e2 && *e2 == L'\0';
}

}  // namespace

const char* usageText()
{
    return "Usage: Paradox.exe [<trainer.json> | --cheat-file <trainer.json>] [--pid <n>]\n"
           "                   [--settings-dir <dir>] [--no-hotkeys]\n"
           "Library (no cheat file): [--catalog <catalog.json>] [--dev] [--no-detect]\n"
           "                [--steam-root <dir>] [--epic-file <file>] [--gog-file <file>]\n"
           "Render harness: --screenshot <out.png> [--size WxH] [--scale <s>] [--frames <n>]\n"
           "                [--delay <ms>] [--mouse X,Y [--click] [--type <text>]]\n"
           "                [--toggle <id>] [--press <id>]\n"
           "                [--fold <category>] [--pin <id>] [--favourite <game id>] [--fit]\n"
           "                [--set <id>=<number>] [--show signatures|presets] [--capture <id> [--key <keys>]]\n"
           "                [--hotkeys] [--page library|updates|help|settings|credits|game:<id>] [--search <text>]\n"
           "                [--processes <a.exe,b.exe>] [--ask <question>] [--splash <seconds>]\n"
           "                [--plugin-state waiting|loaded|failed]\n"
           "                [--update-state checking|current|available|downloading|ready|failed]\n"
           "Window: [--no-splash] skips the startup animation once. [--minimized] starts minimized.\n"
           "        [--no-update] does not look for updates in this run. [--updated] says once that\n"
           "        this copy has just been updated (the installer passes it).\n"
           "No window: --check-update asks for the newest version, prints the answer and exits.\n";
}

AppArgs parseArgs(const std::vector<std::wstring>& args)
{
    AppArgs a;
    bool hotkeysGiven = false, hotkeysValue = true;
    auto fail = [&a](const std::string& msg) {
        if (a.error.empty()) a.error = msg;
    };
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& arg = args[i];
        auto next = [&](std::wstring& out) {
            if (i + 1 >= args.size()) {
                fail(narrow(arg) + " needs a value");
                return false;
            }
            out = args[++i];
            return true;
        };
        std::wstring v;
        if (arg == L"--help" || arg == L"-h" || arg == L"/?") {
            a.help = true;
        } else if (arg == L"--cheat-file") {
            if (next(v)) a.cheatFile = v;
        } else if (arg == L"--pid") {
            long long n = 0;
            if (next(v) && !parseInt(v, 1, 0xFFFFFFFFll, n)) fail("--pid needs a process id");
            a.pid = static_cast<uint32_t>(n);
        } else if (arg == L"--settings-dir") {
            if (next(v)) a.settingsDir = v;
        } else if (arg == L"--no-hotkeys") {
            hotkeysGiven = true;
            hotkeysValue = false;
        } else if (arg == L"--hotkeys") {
            hotkeysGiven = true;
            hotkeysValue = true;
        } else if (arg == L"--catalog") {
            if (next(v)) a.catalog = v;
        } else if (arg == L"--dev") {
            a.dev = true;
        } else if (arg == L"--no-detect") {
            a.noDetect = true;
        } else if (arg == L"--steam-root") {
            if (next(v)) a.steamRoot = v;
        } else if (arg == L"--epic-file") {
            if (next(v)) a.epicFile = v;
        } else if (arg == L"--gog-file") {
            if (next(v)) a.gogFile = v;
        } else if (arg == L"--page") {
            if (next(v)) {
                a.page = narrow(v);
                if (a.page != "library" && a.page != "updates" && a.page != "help" && a.page != "settings" && a.page != "credits" &&
                    a.page.rfind("game:", 0) != 0)
                    fail("--page knows: library, updates, help, settings, credits, game:<id>");
            }
        } else if (arg == L"--search") {
            if (next(v)) a.search = narrow(v);
        } else if (arg == L"--processes") {
            if (next(v)) {
                a.processes = narrow(v);
                a.processesGiven = true;
            }
        } else if (arg == L"--ask") {
            if (next(v)) a.ask = narrow(v);
        } else if (arg == L"--plugin-state") {
            if (next(v)) {
                a.pluginState = narrow(v);
                if (a.pluginState != "waiting" && a.pluginState != "loaded" && a.pluginState != "failed") fail("--plugin-state knows: waiting, loaded, failed");
            }
        } else if (arg == L"--update-state") {
            if (next(v)) {
                a.updateState = narrow(v);
                static const char* const kStates[] = {"checking", "current", "available", "downloading", "ready", "failed"};
                bool known = false;
                for (const char* s : kStates) known = known || a.updateState == s;
                if (!known) fail("--update-state knows: checking, current, available, downloading, ready, failed");
            }
        } else if (arg == L"--no-update") {
            a.noUpdate = true;
        } else if (arg == L"--updated") {
            a.updated = true;
        } else if (arg == L"--check-update") {
            a.checkUpdate = true;
        } else if (arg == L"--splash") {
            if (next(v)) {
                double t = 0;
                if (!parseNumber(v, t) || t < 0 || t > 10) fail("--splash needs a time in seconds (0 to 10)");
                a.splashAt = t;
            }
        } else if (arg == L"--no-splash") {
            a.noSplash = true;
        } else if (arg == L"--minimized") {
            a.minimized = true;
        } else if (arg == L"--screenshot") {
            if (next(v)) a.screenshot = v;
        } else if (arg == L"--size") {
            double w = 0, h = 0;
            if (next(v)) {
                if (!parsePair(v, L'x', w, h) || w < 200 || h < 200 || w > 8192 || h > 8192) fail("--size needs WxH, e.g. 1280x800");
                a.width = static_cast<int>(w);
                a.height = static_cast<int>(h);
            }
        } else if (arg == L"--scale") {
            if (next(v)) {
                wchar_t* end = nullptr;
                const double s = std::wcstod(v.c_str(), &end);
                if (!end || *end != L'\0' || s < 0.5 || s > 4.0) fail("--scale needs a number from 0.5 to 4");
                a.scale = static_cast<float>(s);
            }
        } else if (arg == L"--frames") {
            long long n = 0;
            if (next(v) && !parseInt(v, 1, 100000, n)) fail("--frames needs a positive number");
            a.frames = static_cast<int>(n);
        } else if (arg == L"--delay") {
            long long n = 0;
            if (next(v) && !parseInt(v, 0, 60000, n)) fail("--delay needs milliseconds (0 to 60000)");
            a.delayMs = static_cast<int>(n);
        } else if (arg == L"--mouse") {
            double x = 0, y = 0;
            if (next(v)) {
                if (!parsePair(v, L',', x, y)) fail("--mouse needs X,Y");
                a.mouseX = static_cast<float>(x);
                a.mouseY = static_cast<float>(y);
            }
        } else if (arg == L"--click") {
            a.click = true;
        } else if (arg == L"--type") {
            if (next(v)) a.typeText = narrow(v);
        } else if (arg == L"--toggle") {
            if (next(v)) a.toggles.push_back(narrow(v));
        } else if (arg == L"--fit") {
            a.fit = true;
        } else if (arg == L"--fold") {
            if (next(v)) a.folds.push_back(narrow(v));
        } else if (arg == L"--pin") {
            if (next(v)) a.pins.push_back(narrow(v));
        } else if (arg == L"--favourite") {
            if (next(v)) a.favourites.push_back(narrow(v));
        } else if (arg == L"--press") {
            if (next(v)) a.presses.push_back(narrow(v));
        } else if (arg == L"--set") {
            if (next(v)) {
                const size_t eq = v.find(L'=');
                if (eq == std::wstring::npos || eq == 0) fail("--set needs <cheat id>=<number>");
                else a.sets.push_back({narrow(v.substr(0, eq)), narrow(v.substr(eq + 1))});
            }
        } else if (arg == L"--show") {
            if (next(v)) {
                if (v != L"signatures" && v != L"presets") fail("--show knows: signatures, presets");
                a.show = narrow(v);
            }
        } else if (arg == L"--capture") {
            if (next(v)) a.capture = narrow(v);
        } else if (arg == L"--key") {
            if (next(v)) a.key = narrow(v);
        } else if (!arg.empty() && arg[0] == L'-' && arg.size() > 1) {
            fail("unknown option " + narrow(arg));
        } else if (a.cheatFile.empty()) {
            a.cheatFile = arg;
        } else {
            fail("more than one cheat file given");
        }
    }
    a.hotkeys = hotkeysGiven ? hotkeysValue : a.screenshot.empty();
    return a;
}

}  // namespace paradox::app
