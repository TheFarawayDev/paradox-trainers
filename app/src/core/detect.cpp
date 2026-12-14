#include "core/detect.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

#include "core/vdf.h"
#include "paradox/json.h"

namespace paradox::app {
namespace {

bool iequals(std::string_view a, std::string_view b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
}

bool readFile(const std::filesystem::path& p, std::string& out)
{
    std::ifstream in(p, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

bool isDir(const std::filesystem::path& p)
{
    std::error_code ec;
    return !p.empty() && std::filesystem::is_directory(p, ec);
}

bool isFile(const std::filesystem::path& p)
{
    std::error_code ec;
    return !p.empty() && std::filesystem::is_regular_file(p, ec);
}

// Relative paths (fixtures) are resolved against 'base'.
std::filesystem::path resolve(const std::filesystem::path& base, const std::string& utf8)
{
    if (utf8.empty()) return {};
    std::filesystem::path p = pathFromUtf8(utf8);
    if (p.is_relative()) p = base / p;
    return p.lexically_normal();
}

std::wstring widen(const std::string& s)
{
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string narrow(const std::wstring& w)
{
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

// A REG_SZ value, or "".
std::wstring regString(HKEY root, const wchar_t* subKey, const wchar_t* value)
{
    DWORD size = 0;
    if (RegGetValueW(root, subKey, value, RRF_RT_REG_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS || size < sizeof(wchar_t)) return {};
    std::wstring s(size / sizeof(wchar_t), L'\0');
    if (RegGetValueW(root, subKey, value, RRF_RT_REG_SZ, nullptr, s.data(), &size) != ERROR_SUCCESS) return {};
    s.resize(wcsnlen(s.c_str(), s.size()));
    return s;
}

std::filesystem::path knownFolder(REFKNOWNFOLDERID id)
{
    PWSTR p = nullptr;
    std::filesystem::path out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) out = p;
    if (p) CoTaskMemFree(p);
    return out;
}

}  // namespace

std::filesystem::path pathFromUtf8(const std::string& s)
{
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

std::string pathToUtf8(const std::filesystem::path& p)
{
    const std::u8string s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

// ============================================================================ Steam
std::filesystem::path steamRootFromRegistry()
{
    const std::wstring p = regString(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath");
    if (p.empty()) return {};
    return std::filesystem::path(p).lexically_normal();
}

std::vector<std::filesystem::path> steamLibraries(const std::filesystem::path& steamRoot, std::string* err)
{
    std::vector<std::filesystem::path> libs;
    if (steamRoot.empty()) return libs;
    auto add = [&](const std::filesystem::path& p) {
        if (!isDir(p)) return;
        for (const auto& l : libs) {
            std::error_code ec;
            if (std::filesystem::equivalent(l, p, ec)) return;
        }
        libs.push_back(p);
    };
    {
        add(steamRoot);
        std::string text;
        const std::filesystem::path file = steamRoot / L"steamapps" / L"libraryfolders.vdf";
        if (!readFile(file, text)) return libs;   // a fresh Steam install may not have one
        vdf::Node doc;
        vdf::Error verr;
        if (!vdf::parse(text, doc, &verr)) {
            if (err) *err = "libraryfolders.vdf: " + verr.message + " (line " + std::to_string(verr.line) + ")";
            return libs;
        }
        const vdf::Node* top = doc.find("libraryfolders");
        if (!top || !top->block) return libs;
        for (const vdf::Node& n : top->children) {
            if (n.key.empty() || !std::all_of(n.key.begin(), n.key.end(), [](char c) { return c >= '0' && c <= '9'; })) continue;
            // Newer clients: "0" { "path" "..." }. Older ones: "1" "D:\\SteamLibrary".
            const std::string p = n.block ? n.get("path") : n.value;
            if (!p.empty()) add(resolve(steamRoot, p));
        }
    }
    return libs;
}

std::optional<SteamApp> findSteamApp(const std::vector<std::filesystem::path>& libraries, int64_t appId)
{
    const std::wstring manifest = L"appmanifest_" + std::to_wstring(appId) + L".acf";
    for (const std::filesystem::path& lib : libraries) {
        std::string text;
        if (!readFile(lib / L"steamapps" / manifest, text)) continue;
        vdf::Node doc;
        if (!vdf::parse(text, doc)) continue;
        const vdf::Node* st = doc.find("AppState");
        if (!st || !st->block) continue;
        const std::string dir = st->get("installdir");
        if (dir.empty()) continue;
        SteamApp app;
        app.appId = appId;
        app.name = st->get("name");
        app.library = lib;
        app.installDir = lib / L"steamapps" / L"common" / pathFromUtf8(dir);
        if (!isDir(app.installDir)) continue;   // manifest left behind by an uninstall
        return app;
    }
    return std::nullopt;
}

std::filesystem::path steamCover(const std::filesystem::path& steamRoot, int64_t appId)
{
    if (steamRoot.empty()) return {};
    const std::filesystem::path cache = steamRoot / L"appcache" / L"librarycache";
    const std::wstring id = std::to_wstring(appId);
    // The portrait cover under its old and new names.
    const wchar_t* names[] = {L"library_600x900.jpg", L"library_600x900_2x.jpg", L"library_capsule.jpg", L"library_capsule_2x.jpg"};
    // Older clients: flat files.
    for (const wchar_t* n : names)
        if (const auto p = cache / (id + L"_" + n); isFile(p)) return p;
    // Newer clients: <appid>\library_600x900.jpg or <appid>\<hash>\library_600x900.jpg.
    const std::filesystem::path dir = cache / id;
    if (!isDir(dir)) return {};
    for (const wchar_t* n : names)
        if (const auto p = dir / n; isFile(p)) return p;
    std::error_code ec;
    std::vector<std::filesystem::path> found;
    for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
        if (!e.is_directory(ec)) continue;
        for (const wchar_t* n : names)
            if (const auto p = e.path() / n; isFile(p)) found.push_back(p);
    }
    if (found.empty()) return {};
    std::sort(found.begin(), found.end());   // deterministic when several hashes exist
    return found.front();
}

// ============================================================================ Epic
std::filesystem::path epicInstalledDefault()
{
    const std::filesystem::path pd = knownFolder(FOLDERID_ProgramData);
    if (pd.empty()) return {};
    return pd / L"Epic" / L"UnrealEngineLauncher" / L"LauncherInstalled.dat";
}

std::vector<EpicApp> readEpicInstalled(const std::filesystem::path& datFile, std::string* err)
{
    std::vector<EpicApp> out;
    std::string text;
    if (datFile.empty() || !readFile(datFile, text)) return out;
    json::Value doc;
    json::Error jerr;
    if (!json::parse(text, doc, jerr)) {
        if (err) *err = "LauncherInstalled.dat: " + jerr.str();
        return out;
    }
    const json::Value* list = doc.isObject() ? doc.find("InstallationList") : nullptr;
    if (!list || !list->isArray()) return out;
    const std::filesystem::path base = datFile.parent_path();
    for (const json::Value& v : list->items()) {
        if (!v.isObject()) continue;
        auto s = [&](const char* k) {
            const json::Value* x = v.find(k);
            return x && x->isString() ? x->asString() : std::string();
        };
        EpicApp a;
        a.appName = s("AppName");
        a.artifactId = s("ArtifactId");
        a.namespaceId = s("NamespaceId");
        a.itemId = s("ItemId");
        a.installDir = resolve(base, s("InstallLocation"));
        if (a.appName.empty() || !isDir(a.installDir)) continue;
        out.push_back(std::move(a));
    }
    return out;
}

const EpicApp* findEpicApp(const std::vector<EpicApp>& apps, const std::string& id)
{
    if (id.empty()) return nullptr;
    for (const EpicApp& a : apps)
        if (iequals(a.appName, id) || iequals(a.artifactId, id)) return &a;
    return nullptr;
}

// ============================================================================ GOG
std::vector<GogApp> readGogRegistry()
{
    std::vector<GogApp> out;
    HKEY games = nullptr;
    const wchar_t* base = L"SOFTWARE\\WOW6432Node\\GOG.com\\Games";
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, base, 0, KEY_READ, &games) != ERROR_SUCCESS) return out;
    for (DWORD i = 0; i < 4096; ++i) {
        wchar_t name[256];
        DWORD len = static_cast<DWORD>(std::size(name));
        const LONG r = RegEnumKeyExW(games, i, name, &len, nullptr, nullptr, nullptr, nullptr);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS) continue;
        const std::wstring sub = std::wstring(base) + L"\\" + name;
        GogApp a;
        a.id = narrow(regString(HKEY_LOCAL_MACHINE, sub.c_str(), L"gameID"));
        if (a.id.empty()) a.id = narrow(name);
        a.name = narrow(regString(HKEY_LOCAL_MACHINE, sub.c_str(), L"gameName"));
        a.dir = regString(HKEY_LOCAL_MACHINE, sub.c_str(), L"path");
        const std::filesystem::path exe = regString(HKEY_LOCAL_MACHINE, sub.c_str(), L"exe");
        if (!exe.empty()) a.exe = exe.is_relative() ? a.dir / exe : exe;
        if (!isDir(a.dir)) continue;
        out.push_back(std::move(a));
    }
    RegCloseKey(games);
    return out;
}

std::vector<GogApp> readGogFixture(const std::filesystem::path& jsonFile, std::string* err)
{
    std::vector<GogApp> out;
    std::string text;
    if (!readFile(jsonFile, text)) {
        if (err) *err = "cannot read " + jsonFile.filename().string();
        return out;
    }
    json::Value doc;
    json::Error jerr;
    if (!json::parse(text, doc, jerr)) {
        if (err) *err = jsonFile.filename().string() + ": " + jerr.str();
        return out;
    }
    const json::Value* list = doc.isObject() ? doc.find("games") : nullptr;
    if (!list || !list->isArray()) return out;
    const std::filesystem::path base = jsonFile.parent_path();
    for (const json::Value& v : list->items()) {
        if (!v.isObject()) continue;
        auto s = [&](const char* k) {
            const json::Value* x = v.find(k);
            return x && x->isString() ? x->asString() : std::string();
        };
        GogApp a;
        a.id = s("gameID");
        a.name = s("gameName");
        a.dir = resolve(base, s("path"));
        const std::string exe = s("exe");
        if (!exe.empty()) a.exe = pathFromUtf8(exe).is_relative() ? (a.dir / pathFromUtf8(exe)).lexically_normal() : pathFromUtf8(exe);
        if (a.id.empty() || !isDir(a.dir)) continue;
        out.push_back(std::move(a));
    }
    return out;
}

const GogApp* findGogApp(const std::vector<GogApp>& apps, int64_t gogId)
{
    const std::string id = std::to_string(gogId);
    for (const GogApp& a : apps)
        if (a.id == id) return &a;
    return nullptr;
}

// ============================================================================ manual games
std::filesystem::path manualGamesPath(const std::filesystem::path& settingsRoot) { return settingsRoot / L"library.json"; }

bool loadManualGames(const std::filesystem::path& file, std::vector<ManualGame>& out, std::string* err)
{
    out.clear();
    std::error_code ec;
    if (!std::filesystem::exists(file, ec)) return true;
    std::string text;
    if (!readFile(file, text)) {
        if (err) *err = "cannot read " + file.filename().string();
        return false;
    }
    json::Value doc;
    json::Error jerr;
    if (!json::parse(text, doc, jerr)) {
        if (err) *err = file.filename().string() + ": " + jerr.str();
        return false;
    }
    const json::Value* list = doc.isObject() ? doc.find("games") : nullptr;
    if (!list || !list->isArray()) return true;
    for (const json::Value& v : list->items()) {
        if (!v.isObject()) continue;
        auto s = [&](const char* k) {
            const json::Value* x = v.find(k);
            return x && x->isString() ? x->asString() : std::string();
        };
        ManualGame g;
        g.id = s("id");
        g.name = s("name");
        g.exe = pathFromUtf8(s("exe"));
        if (g.id.empty() || g.exe.empty()) continue;
        if (g.name.empty()) g.name = pathToUtf8(g.exe.stem());
        out.push_back(std::move(g));
    }
    return true;
}

bool saveManualGames(const std::filesystem::path& file, const std::vector<ManualGame>& games, std::string* err)
{
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    std::string text = "{\n  \"format\": 1,\n  \"x_note\": \"Games added to the Paradox library by hand (Add game).\",\n  \"games\": [";
    for (size_t i = 0; i < games.size(); ++i) {
        const ManualGame& g = games[i];
        text += i ? ",\n" : "\n";
        text += "    { \"id\": " + json::quote(g.id) + ", \"name\": " + json::quote(g.name) + ", \"exe\": " + json::quote(pathToUtf8(g.exe)) + " }";
    }
    text += games.empty() ? "]\n}\n" : "\n  ]\n}\n";
    std::filesystem::path tmp = file;
    tmp += L".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out || !out.write(text.data(), static_cast<std::streamsize>(text.size()))) {
            if (err) *err = "cannot write " + tmp.filename().string();
            return false;
        }
    }
    if (!MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        if (err) *err = "cannot replace " + file.filename().string() + " (error " + std::to_string(GetLastError()) + ")";
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

// ============================================================================ exe files
std::optional<PeInfo> readPeInfo(const std::filesystem::path& exe)
{
    std::ifstream in(exe, std::ios::binary);
    if (!in) return std::nullopt;
    unsigned char dos[64] = {};
    if (!in.read(reinterpret_cast<char*>(dos), sizeof(dos)) || dos[0] != 'M' || dos[1] != 'Z') return std::nullopt;
    const uint32_t lfanew = static_cast<uint32_t>(dos[0x3C]) | (static_cast<uint32_t>(dos[0x3D]) << 8) | (static_cast<uint32_t>(dos[0x3E]) << 16) |
                            (static_cast<uint32_t>(dos[0x3F]) << 24);
    if (lfanew < 64 || lfanew > 0x10000000) return std::nullopt;
    unsigned char nt[24 + 60] = {};   // signature, file header, start of the optional header
    in.seekg(lfanew);
    if (!in.read(reinterpret_cast<char*>(nt), sizeof(nt))) return std::nullopt;
    if (nt[0] != 'P' || nt[1] != 'E' || nt[2] != 0 || nt[3] != 0) return std::nullopt;
    auto u32 = [&](size_t o) {
        return static_cast<uint32_t>(nt[o]) | (static_cast<uint32_t>(nt[o + 1]) << 8) | (static_cast<uint32_t>(nt[o + 2]) << 16) |
               (static_cast<uint32_t>(nt[o + 3]) << 24);
    };
    PeInfo info;
    info.timestamp = u32(8);
    info.sizeOfImage = u32(24 + 56);   // same offset in PE32 and PE32+
    return info;
}

std::filesystem::path findExe(const std::filesystem::path& dir, const std::string& exeName, int maxDepth)
{
    if (exeName.empty() || !isDir(dir)) return {};
    const std::wstring want = widen(exeName);
    std::vector<std::pair<std::filesystem::path, int>> queue{{dir, 0}};
    size_t folders = 0;
    for (size_t qi = 0; qi < queue.size() && folders < 400; ++qi, ++folders) {
        const auto [cur, depth] = queue[qi];
        std::error_code ec;
        std::vector<std::filesystem::path> subdirs;
        for (const auto& e : std::filesystem::directory_iterator(cur, std::filesystem::directory_options::skip_permission_denied, ec)) {
            std::error_code ec2;
            if (e.is_regular_file(ec2)) {
                if (CompareStringOrdinal(e.path().filename().c_str(), -1, want.c_str(), -1, TRUE) == CSTR_EQUAL) return e.path();
            } else if (e.is_directory(ec2) && depth < maxDepth && !e.is_symlink(ec2)) {
                subdirs.push_back(e.path());
            }
        }
        std::sort(subdirs.begin(), subdirs.end());
        for (auto& s : subdirs) queue.push_back({s, depth + 1});
    }
    return {};
}

}  // namespace paradox::app
