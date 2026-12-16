// The installer without its window: the payload format, installing, updating and removing.
// Everything is written to a scratch folder in the build tree; shortcuts go to scratch folders
// there and registry values to a test key of this process (HKCU\Software\ParadoxSetupTest\<pid>),
// never to the real Start menu, desktop, installed-apps list or startup list. The last test runs
// the real Paradox-Setup.exe and Uninstall.exe with /S /NOREGISTER into the same scratch tree.
#include <windows.h>

#include <objbase.h>

#include <filesystem>
#include <string>
#include <vector>

#include "install.h"
#include "pack.h"
#include "running.h"
#include "test_framework.h"

using namespace paradox;
using namespace paradox::setup;
namespace fs = std::filesystem;

namespace {

fs::path scratch(const std::string& name)
{
    const auto dir = test::workDir() / "setup" / name;
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    return dir;
}

PackFile file(const std::string& path, const std::string& text)
{
    PackFile f;
    f.path = path;
    f.data.assign(text.begin(), text.end());
    return f;
}

std::vector<PackFile> appFiles()
{
    return {file("Paradox.exe", "app"), file("Uninstall.exe", "un"), file("games/catalog.json", "{}"), file("games/demo/trainer.json", "{\"a\":1}"),
            file("licenses/imgui.txt", "MIT")};
}

std::wstring testKey(const wchar_t* leaf)
{
    return L"Software\\ParadoxSetupTest\\" + std::to_wstring(GetCurrentProcessId()) + L"\\" + leaf;
}

Places scratchPlaces(const fs::path& root)
{
    Places p;
    p.startMenu = root / "startmenu";
    p.desktop = root / "desktop";
    p.uninstallKey = testKey(L"Uninstall");
    p.runKey = testKey(L"Run");
    return p;
}

void setValue(const std::wstring& keyPath, const wchar_t* name, const std::wstring& value)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, keyPath.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) return;
    RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()), static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
}

bool hasValue(const std::wstring& keyPath, const wchar_t* name)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, keyPath.c_str(), 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) return false;
    const bool has = RegQueryValueExW(key, name, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
    RegCloseKey(key);
    return has;
}

bool hasKey(const std::wstring& keyPath)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, keyPath.c_str(), 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) return false;
    RegCloseKey(key);
    return true;
}

struct TestKeyCleanup {
    ~TestKeyCleanup() { RegDeleteTreeW(HKEY_CURRENT_USER, (L"Software\\ParadoxSetupTest\\" + std::to_wstring(GetCurrentProcessId())).c_str()); }
};

struct Com {
    Com() { CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); }
    ~Com() { CoUninitialize(); }
};

int run(const fs::path& exe, const std::wstring& args)
{
    std::wstring cmd = L"\"" + exe.wstring() + L"\" " + args;
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return -1;
    WaitForSingleObject(pi.hProcess, 120000);
    DWORD code = 0xFFFF;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<int>(code);
}

// A stand-in for a running Paradox (stand_in.cpp), started by the test and ended with it.
struct Running {
    HANDLE process = nullptr;
    Running() = default;
    Running(const Running&) = delete;
    Running& operator=(const Running&) = delete;
    ~Running()
    {
        if (!process) return;
        TerminateProcess(process, 9);
        WaitForSingleObject(process, 5000);
        CloseHandle(process);
    }
    bool start(const fs::path& exe, const wchar_t* args = L"")
    {
        std::wstring cmd = L"\"" + exe.wstring() + L"\" " + args;
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return false;
        CloseHandle(pi.hThread);
        process = pi.hProcess;
        WaitForInputIdle(process, *args ? 200 : 10000);   // its window is there
        return true;
    }
    bool alive() const { return WaitForSingleObject(process, 0) == WAIT_TIMEOUT; }
    DWORD exitCode() const
    {
        DWORD code = 0xFFFF;
        GetExitCodeProcess(process, &code);
        return code;
    }
};

void putStandIn(const fs::path& dir)
{
    std::error_code ec;
    fs::create_directories(dir, ec);
    fs::copy_file(fs::path(PARADOX_STAND_IN_EXE), dir / kAppExe, fs::copy_options::overwrite_existing, ec);
}

}  // namespace

// ------------------------------------------------------------------ the payload
TEST(setup_pack_roundtrip)
{
    std::vector<PackFile> in = appFiles();
    in.push_back(file("empty.bin", ""));
    PackFile big;
    big.path = "data/big.bin";
    big.data.resize(300000);
    for (size_t i = 0; i < big.data.size(); ++i) big.data[i] = static_cast<uint8_t>((i * 31) ^ (i >> 7));
    in.push_back(big);

    std::vector<uint8_t> packed;
    std::string err;
    REQUIRE(WritePack(in, packed, err));
    std::vector<PackFile> out;
    REQUIRE(ReadPack(packed.data(), packed.size(), out, err));
    REQUIRE(out.size() == in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        CHECK_EQ(out[i].path, in[i].path);
        CHECK(out[i].data == in[i].data);
    }
}

TEST(setup_pack_rejects_damage)
{
    std::vector<uint8_t> packed;
    std::string err;
    REQUIRE(WritePack(appFiles(), packed, err));
    std::vector<PackFile> out;

    std::vector<uint8_t> flipped = packed;
    flipped[flipped.size() / 2] ^= 0x5A;
    CHECK(!ReadPack(flipped.data(), flipped.size(), out, err));
    CHECK(out.empty());

    CHECK(!ReadPack(packed.data(), packed.size() / 2, out, err));   // cut short
    std::vector<uint8_t> other = packed;
    other[0] = 'X';
    CHECK(!ReadPack(other.data(), other.size(), out, err));         // not a payload
    CHECK(!ReadPack(nullptr, 0, out, err));
}

TEST(setup_pack_paths_stay_inside)
{
    CHECK(SafeRelPath("Paradox.exe"));
    CHECK(SafeRelPath("games/demo/trainer.json"));
    CHECK(!SafeRelPath(""));
    CHECK(!SafeRelPath("../evil.exe"));
    CHECK(!SafeRelPath("games/../../evil.exe"));
    CHECK(!SafeRelPath("/windows/evil.exe"));
    CHECK(!SafeRelPath("C:/evil.exe"));
    CHECK(!SafeRelPath("games\\evil.exe"));
    CHECK(!SafeRelPath("games//evil.exe"));
    CHECK(!SafeRelPath("games/evil.exe/"));
    CHECK(!SafeRelPath("name:stream"));

    std::vector<uint8_t> packed;
    std::string err;
    CHECK(!WritePack({file("../evil.exe", "x")}, packed, err));
}

// ------------------------------------------------------------------ install, update, remove
TEST(setup_install_update_remove)
{
    const Com com;
    const TestKeyCleanup cleanup;
    const fs::path root = scratch("install");
    const fs::path dir = root / "Paradox";
    const Places places = scratchPlaces(root);

    InstallOptions o;
    o.dir = dir;
    o.version = L"1.0.0";
    o.desktop = true;
    uint64_t lastDone = 0, lastTotal = 0;
    const Outcome first = Install(appFiles(), o, places, [&](uint64_t done, uint64_t total, const std::string&) {
        lastDone = done;
        lastTotal = total;
    });
    REQUIRE(first.ok);
    CHECK(lastTotal > 0);
    CHECK_EQ(lastDone, lastTotal);
    CHECK_EQ(test::readText(dir / "Paradox.exe"), std::string("app"));
    CHECK_EQ(test::readText(dir / "games" / "demo" / "trainer.json"), std::string("{\"a\":1}"));
    CHECK(HasInstall(dir));
    CHECK(fs::exists(places.startMenu / kShortcutName));
    CHECK(fs::exists(places.desktop / kShortcutName));
    CHECK(ShortcutTarget(places.startMenu / kShortcutName) == dir / kAppExe);
    // The shortcuts carry the app's identity, which is what lets them be pinned.
    CHECK(ShortcutAppId(places.startMenu / kShortcutName) == kAppUserModelId);
    CHECK(ShortcutAppId(places.desktop / kShortcutName) == kAppUserModelId);
    const auto found = FindInstalled(places);
    REQUIRE(found.has_value());
    CHECK(found->dir == dir);
    CHECK(found->version == L"1.0.0");

    // The user's own file in the folder, and their startup entries.
    test::writeText(dir / "notes.txt", "mine");
    setValue(places.runKey, L"Paradox", L"\"" + (dir / kAppExe).wstring() + L"\" --minimized");
    setValue(places.runKey, L"Other", L"C:\\other.exe");

    // An update with one file gone and no desktop shortcut.
    std::vector<PackFile> next = {file("Paradox.exe", "app2"), file("Uninstall.exe", "un2"), file("games/catalog.json", "{\"v\":2}"), file("licenses/imgui.txt", "MIT")};
    o.version = L"1.1.0";
    o.desktop = false;
    REQUIRE(Install(next, o, places).ok);
    CHECK_EQ(test::readText(dir / "Paradox.exe"), std::string("app2"));
    CHECK(!fs::exists(dir / "games" / "demo"));                  // the stale file and its folder went
    CHECK(fs::exists(dir / "games" / "catalog.json"));
    CHECK(!fs::exists(places.desktop / kShortcutName));
    CHECK(fs::exists(places.startMenu / kShortcutName));
    CHECK(FindInstalled(places)->version == L"1.1.0");
    CHECK_EQ(test::readText(dir / "notes.txt"), std::string("mine"));

    REQUIRE(Uninstall(dir, places).ok);
    CHECK(!fs::exists(dir / "Paradox.exe"));
    CHECK(!fs::exists(dir / "games"));
    CHECK(!fs::exists(dir / kManifestName));
    CHECK_EQ(test::readText(dir / "notes.txt"), std::string("mine"));   // not ours: it and its folder stay
    CHECK(!fs::exists(places.startMenu / kShortcutName));
    CHECK(!hasKey(places.uninstallKey));
    CHECK(!hasValue(places.runKey, L"Paradox"));
    CHECK(hasValue(places.runKey, L"Other"));
    CHECK(!FindInstalled(places).has_value());
}

TEST(setup_remove_takes_the_folder_when_it_is_empty)
{
    const Com com;
    const fs::path root = scratch("clean");
    const fs::path dir = root / "Paradox";
    InstallOptions o;
    o.dir = dir;
    o.version = L"1.0.0";
    REQUIRE(Install(appFiles(), o, Places{}).ok);
    REQUIRE(Uninstall(dir, Places{}).ok);
    CHECK(!fs::exists(dir));
    CHECK(fs::exists(root));
}

TEST(setup_remove_refuses_a_folder_that_is_not_an_install)
{
    const fs::path root = scratch("notours");
    test::writeText(root / "Paradox.exe", "something else");
    const Outcome out = Uninstall(root, Places{});
    CHECK(!out.ok);
    CHECK(!out.message.empty());
    CHECK(fs::exists(root / "Paradox.exe"));
}

TEST(setup_install_says_when_the_app_is_open)
{
    const Com com;
    const fs::path root = scratch("inuse");
    const fs::path dir = root / "Paradox";
    InstallOptions o;
    o.dir = dir;
    o.version = L"1.0.0";
    REQUIRE(Install(appFiles(), o, Places{}).ok);

    // Held the way a running program holds its exe.
    const HANDLE held = CreateFileW((dir / kAppExe).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    REQUIRE(held != INVALID_HANDLE_VALUE);
    const Outcome busy = Install({file("Paradox.exe", "new"), file("games/catalog.json", "new")}, o, Places{});
    CHECK(!busy.ok);
    CHECK(busy.inUse);
    CHECK_EQ(test::readText(dir / "games" / "catalog.json"), std::string("{}"));   // nothing was written
    const Outcome stuck = Uninstall(dir, Places{});
    CHECK(!stuck.ok);
    CHECK(stuck.inUse);
    CHECK(fs::exists(dir / "games" / "catalog.json"));
    CloseHandle(held);

    CHECK(Install({file("Paradox.exe", "new"), file("games/catalog.json", "new")}, o, Places{}).ok);
    CHECK_EQ(test::readText(dir / "Paradox.exe"), std::string("new"));
}

// ------------------------------------------------------------------ copies that run
TEST(setup_closes_every_copy_in_the_folder_and_no_other)
{
    const fs::path root = scratch("closing");
    putStandIn(root / "Paradox");
    putStandIn(root / "Other");
    Running a, b, c, other;
    REQUIRE(a.start(root / "Paradox" / kAppExe));
    REQUIRE(b.start(root / "Paradox" / kAppExe));
    REQUIRE(c.start(root / "Paradox" / kAppExe));
    REQUIRE(other.start(root / "Other" / kAppExe));
    CHECK_EQ(CountRunning(root / "Paradox"), size_t(3));

    const CloseResult r = CloseRunning(root / "Paradox");
    CHECK_EQ(r.found, size_t(3));
    CHECK_EQ(r.ended, size_t(0));   // each quit by itself
    CHECK_EQ(r.left, size_t(0));
    CHECK(!a.alive() && !b.alive() && !c.alive());
    CHECK_EQ(a.exitCode(), DWORD(0));
    CHECK_EQ(test::readText(root / "Paradox" / "quit.txt").substr(0, 4), std::string("quit"));
    CHECK(other.alive());
    CHECK_EQ(CloseRunning(root / "Paradox").found, size_t(0));
}

TEST(setup_ends_a_copy_that_does_not_quit)
{
    const fs::path dir = scratch("stuck") / "Paradox";
    putStandIn(dir);
    Running a;
    REQUIRE(a.start(dir / kAppExe, L"stuck"));
    const CloseResult r = CloseRunning(dir, 700);
    CHECK_EQ(r.ended, size_t(1));
    CHECK_EQ(r.left, size_t(0));
    CHECK(!a.alive());
}

TEST(setup_replaces_a_trainer_that_a_game_has_loaded)
{
    const Com com;
    const fs::path dir = scratch("loaded") / "Paradox";
    wchar_t sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    const std::string real = test::readText(fs::path(sys) / "version.dll");   // any real library
    REQUIRE(real.size() > 1000);
    InstallOptions o;
    o.dir = dir;
    o.version = L"1.0.0";
    REQUIRE(Install({file("Paradox.exe", "app"), file("games/demo/trainer.dll", real)}, o, Places{}).ok);
    const fs::path dll = dir / "games" / "demo" / "trainer.dll";
    fs::path aside = dll;
    aside += L".old";

    HMODULE loaded = LoadLibraryW(dll.c_str());   // this process is the game
    REQUIRE(loaded != nullptr);
    const std::vector<PackFile> next = {file("Paradox.exe", "app2"), file("games/demo/trainer.dll", "new trainer")};
    CHECK(Install(next, o, Places{}).ok);
    CHECK_EQ(test::readText(dll), std::string("new trainer"));
    CHECK_EQ(test::readText(dir / "Paradox.exe"), std::string("app2"));
    CHECK(fs::exists(aside));
    CHECK(Install(next, o, Places{}).ok);       // again, with the old one still loaded
    const Outcome stuck = Uninstall(dir, Places{});
    CHECK(stuck.inUse);                         // removing has to wait for the game
    CHECK(fs::exists(dll));

    FreeLibrary(loaded);
    CHECK(Install(next, o, Places{}).ok);
    CHECK(!fs::exists(aside));
    CHECK(Uninstall(dir, Places{}).ok);
    CHECK(!fs::exists(dir));
}

TEST(setup_picked_folder)
{
    const fs::path root = scratch("pick");
    fs::create_directories(root / "empty");
    fs::create_directories(root / "full");
    test::writeText(root / "full" / "file.txt", "x");
    fs::create_directories(root / "Paradox");
    test::writeText(root / "Paradox" / "file.txt", "x");

    CHECK(DirForPick(root / "empty") == root / "empty");
    CHECK(DirForPick(root / "new") == root / "new");
    CHECK(DirForPick(root / "full") == root / "full" / "Paradox");   // never straight into a folder with other things in it
    CHECK(DirForPick(root / "Paradox") == root / "Paradox");
    CHECK(DirForPick(fs::path()) == DefaultDir());
}

// ------------------------------------------------------------------ the real programs
TEST(setup_real_installer_and_uninstaller)
{
    const fs::path setup = fs::path(PARADOX_SETUP_EXE);
    REQUIRE(fs::exists(setup));
    const fs::path root = scratch("real");
    const fs::path dir = root / "Paradox";

    CHECK_EQ(run(setup, L"/S /NOREGISTER \"/D=" + dir.wstring() + L"\""), 0);
    CHECK(fs::exists(dir / kAppExe));
    CHECK(fs::exists(dir / kUninstallExe));
    CHECK(fs::exists(dir / "games" / "catalog.json"));
    CHECK(HasInstall(dir));
    CHECK(fs::file_size(dir / kAppExe) > 100000);

    // The uninstaller hands over to a copy of itself in %TEMP% and returns; the copy removes the
    // install a moment later.
    CHECK_EQ(run(dir / kUninstallExe, L"/S /NOREGISTER"), 0);
    for (int i = 0; i < 300 && fs::exists(dir); ++i) Sleep(100);
    CHECK(!fs::exists(dir));
}

TEST(setup_real_update_with_copies_running)
{
    const fs::path root = scratch("realupdate");
    const fs::path dir = root / "Paradox";
    putStandIn(dir);
    Running a, b, stuck;
    REQUIRE(a.start(dir / kAppExe));
    REQUIRE(b.start(dir / kAppExe));
    REQUIRE(stuck.start(dir / kAppExe, L"stuck"));
    const std::wstring args = L"/UPDATE /S /NOREGISTER /NOSTART /WAITPID=" + std::to_wstring(GetProcessId(a.process)) + L" \"/D=" + dir.wstring() + L"\"";
    CHECK_EQ(run(fs::path(PARADOX_SETUP_EXE), args), 0);
    CHECK(!a.alive() && !b.alive() && !stuck.alive());
    CHECK_EQ(a.exitCode(), DWORD(0));
    CHECK(HasInstall(dir));
    CHECK(fs::file_size(dir / kAppExe) != fs::file_size(fs::path(PARADOX_STAND_IN_EXE)));
    CHECK_EQ(CountRunning(dir), size_t(0));
}
