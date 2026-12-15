#include "core/library.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

#include "core/settings.h"
#include "paradox/json.h"

namespace paradox::app {
namespace {

std::string lower(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::wstring widen(const std::string& s)
{
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

bool fileExists(const std::filesystem::path& p)
{
    std::error_code ec;
    return !p.empty() && std::filesystem::exists(p, ec);
}

// The cheat file's "game" object, parsed into doc; null when the file cannot be read.
const json::Value* readGameObject(const std::filesystem::path& cheatFile, json::Value& doc)
{
    std::ifstream in(cheatFile, std::ios::binary);
    if (!in) return nullptr;
    std::ostringstream ss;
    ss << in.rdbuf();
    json::Error err;
    if (!json::parse(ss.str(), doc, err) || !doc.isObject()) return nullptr;
    const json::Value* game = doc.find("game");
    return game && game->isObject() ? game : nullptr;
}

// game.builds describes the module the signatures are matched in (game.module). That is the exe
// for most games, and a DLL beside it for others (a Unity IL2CPP game's GameAssembly.dll), so the
// file compared here is that module. When the module file is not found there is no claim.
void checkBuild(LibraryGame& g, const std::string& module)
{
    g.build = BuildMatch::Unknown;
    if (g.exe.empty()) return;
    std::filesystem::path file = g.exe;
    const std::wstring want = widen(module);
    if (!want.empty() && CompareStringOrdinal(g.exe.filename().c_str(), -1, want.c_str(), -1, TRUE) != CSTR_EQUAL) {
        file = g.exe.parent_path() / want;
        if (!fileExists(file)) return;
    }
    const auto pe = readPeInfo(file);
    if (!pe) return;
    g.exeTimestamp = pe->timestamp;
    if (g.builds.empty()) return;   // nothing to compare against: no claim either way
    for (const TrainerBuild& b : g.builds)
        if (b.peTimestamp == pe->timestamp) {
            g.build = BuildMatch::Verified;
            g.buildLabel = b.label;
            return;
        }
    g.build = BuildMatch::NotVerified;
}

}  // namespace

const char* installSourceName(InstallSource s)
{
    switch (s) {
    case InstallSource::None: return "";
    case InstallSource::Steam: return "Steam";
    case InstallSource::Epic: return "Epic Games";
    case InstallSource::Gog: return "GOG";
    case InstallSource::Manual: return "Added by you";
    }
    return "";
}

bool LibraryGame::hasTrainer() const
{
    return inCatalog && !cheatFile.empty() && (entry.status == TrainerStatus::Ready || entry.status == TrainerStatus::Beta);
}

bool LibraryGame::isPlugin() const
{
    return inCatalog && !entry.plugin.empty() && (entry.status == TrainerStatus::Ready || entry.status == TrainerStatus::Beta);
}

bool LibraryGame::hasPlugin() const { return isPlugin() && !pluginDll.empty(); }

Detected detectInstalled(const DetectSources& src, const std::filesystem::path& manualFile)
{
    Detected d;
    std::string err;
    if (src.steam) {
        d.steamRoot = src.steamRoot.empty() ? steamRootFromRegistry() : src.steamRoot;
        d.steamLibraries = steamLibraries(d.steamRoot, &err);
        if (!err.empty()) d.problems.push_back("Steam: " + err);
    }
    if (src.epic) {
        err.clear();
        d.epic = readEpicInstalled(src.epicFile.empty() ? epicInstalledDefault() : src.epicFile, &err);
        if (!err.empty()) d.problems.push_back("Epic: " + err);
    }
    if (src.gog) {
        err.clear();
        d.gog = src.gogFixture.empty() ? readGogRegistry() : readGogFixture(src.gogFixture, &err);
        if (!err.empty()) d.problems.push_back("GOG: " + err);
    }
    if (!manualFile.empty()) {
        err.clear();
        if (!loadManualGames(manualFile, d.manual, &err)) d.problems.push_back("Your games: " + err);
    }
    return d;
}

std::string readTrainerModule(const std::filesystem::path& cheatFile)
{
    json::Value doc;
    const json::Value* game = readGameObject(cheatFile, doc);
    const json::Value* module = game ? game->find("module") : nullptr;
    return module && module->isString() ? module->asString() : std::string();
}

std::vector<TrainerBuild> readTrainerBuilds(const std::filesystem::path& cheatFile)
{
    std::vector<TrainerBuild> out;
    json::Value doc;
    const json::Value* game = readGameObject(cheatFile, doc);
    const json::Value* builds = game ? game->find("builds") : nullptr;
    if (!builds || !builds->isArray()) return out;
    for (const json::Value& b : builds->items()) {
        if (!b.isObject()) continue;
        const json::Value* ts = b.find("pe_timestamp");
        if (!ts || !ts->isString()) continue;
        TrainerBuild tb;
        try {
            tb.peTimestamp = static_cast<uint32_t>(std::stoul(ts->asString(), nullptr, 16));
        } catch (...) {
            continue;
        }
        if (const json::Value* l = b.find("label"); l && l->isString()) tb.label = l->asString();
        out.push_back(tb);
    }
    return out;
}

bool ownedInLibrary(const LibraryGame& g, bool dev) { return g.installed || (dev && g.inCatalog && g.entry.hidden); }

size_t trainerCount(const Catalog& catalog)
{
    size_t n = 0;
    for (const CatalogEntry& e : catalog.games)
        if (!e.hidden && (e.status == TrainerStatus::Ready || e.status == TrainerStatus::Beta || e.status == TrainerStatus::Legacy)) ++n;
    return n;
}

std::vector<LibraryGame> buildLibrary(const Catalog& catalog, const Detected& found, bool dev)
{
    std::vector<LibraryGame> out;
    for (const CatalogEntry& e : catalog.games) {
        if (e.hidden && !dev) continue;
        LibraryGame g;
        g.entry = e;
        g.inCatalog = true;
        g.cheatFile = catalog.cheatFile(e);
        if (!fileExists(g.cheatFile)) g.cheatFile.clear();
        g.pluginDll = catalog.pluginFile(e);
        if (!fileExists(g.pluginDll)) g.pluginDll.clear();
        // Store installs first, in the order Steam, Epic, GOG; a game added by hand otherwise.
        if (e.steam && !found.steamLibraries.empty()) {
            if (const auto app = findSteamApp(found.steamLibraries, *e.steam)) {
                g.installed = true;
                g.source = InstallSource::Steam;
                g.installDir = app->installDir;
            }
        }
        if (!g.installed && !e.epic.empty())
            if (const EpicApp* a = findEpicApp(found.epic, e.epic)) {
                g.installed = true;
                g.source = InstallSource::Epic;
                g.installDir = a->installDir;
            }
        if (!g.installed && e.gog)
            if (const GogApp* a = findGogApp(found.gog, *e.gog)) {
                g.installed = true;
                g.source = InstallSource::Gog;
                g.installDir = a->dir;
                if (fileExists(a->exe)) g.exe = a->exe;
            }
        for (const ManualGame& m : found.manual)
            if (m.id == e.id) {
                g.manual = true;
                if (!g.installed && fileExists(m.exe)) {
                    g.installed = true;
                    g.source = InstallSource::Manual;
                    g.installDir = m.exe.parent_path();
                    g.exe = m.exe;
                }
            }
        if (g.installed && g.exe.empty()) g.exe = findExe(g.installDir, e.process);
        if (e.steam) g.cover = steamCover(found.steamRoot, *e.steam);
        if (g.installed && !g.cheatFile.empty()) {
            g.builds = readTrainerBuilds(g.cheatFile);
            checkBuild(g, readTrainerModule(g.cheatFile));
        }
        out.push_back(std::move(g));
    }
    // Games added by hand that are not in the catalog.
    for (const ManualGame& m : found.manual) {
        if (catalog.find(m.id)) continue;
        LibraryGame g;
        g.entry.id = m.id;
        g.entry.name = m.name;
        g.entry.process = pathToUtf8(m.exe.filename());
        g.entry.status = TrainerStatus::Planned;
        g.manual = true;
        g.installed = fileExists(m.exe);
        g.source = g.installed ? InstallSource::Manual : InstallSource::None;
        g.installDir = m.exe.parent_path();
        if (g.installed) g.exe = m.exe;
        out.push_back(std::move(g));
    }
    sortLibrary(out);
    return out;
}

void sortLibrary(std::vector<LibraryGame>& games)
{
    std::stable_sort(games.begin(), games.end(), [](const LibraryGame& a, const LibraryGame& b) {
        if (a.installed != b.installed) return a.installed;
        const bool ta = a.inCatalog && a.entry.status != TrainerStatus::Planned;
        const bool tb = b.inCatalog && b.entry.status != TrainerStatus::Planned;
        if (ta != tb) return ta;
        const std::string na = lower(a.entry.name), nb = lower(b.entry.name);
        if (na != nb) return na < nb;
        return a.entry.id < b.entry.id;
    });
}

void favouritesFirst(std::vector<LibraryGame>& games, const std::vector<std::string>& favourites)
{
    if (favourites.empty()) return;
    std::stable_partition(games.begin(), games.end(), [&](const LibraryGame& g) {
        return std::find(favourites.begin(), favourites.end(), g.entry.id) != favourites.end();
    });
}

bool matchesSearch(const LibraryGame& g, const std::string& query)
{
    const std::string q = lower(trim(query));
    if (q.empty()) return true;
    return lower(g.entry.name).find(q) != std::string::npos || lower(g.entry.id).find(q) != std::string::npos ||
           lower(g.entry.process).find(q) != std::string::npos;
}

std::vector<Badge> libraryBadges(const LibraryGame& g)
{
    std::vector<Badge> out;
    if (!g.inCatalog) {
        out.push_back({"No trainer yet", BadgeTone::Muted, "This game is not in the Paradox catalog yet."});
    } else {
        switch (g.entry.status) {
        case TrainerStatus::Legacy:
            out.push_back({"Own launcher", BadgeTone::Info,
                           "This trainer still runs with its own launcher; it moves into the Paradox app in a later update."});
            break;
        case TrainerStatus::Planned:
            out.push_back({"Planned", BadgeTone::Muted, "A trainer for this game is planned but not available yet."});
            break;
        case TrainerStatus::Ready:
        case TrainerStatus::Beta:
            if (g.isPlugin()) {
                if (!g.hasPlugin())
                    out.push_back({"Trainer missing", BadgeTone::Warn, "The catalog lists a trainer, but its file is not in this copy of Paradox."});
                else
                    out.push_back({g.entry.status == TrainerStatus::Beta ? "Beta trainer" : "Trainer ready", g.entry.status == TrainerStatus::Beta ? BadgeTone::Info : BadgeTone::Good,
                                   "Runs inside the game. Paradox starts the game and loads the trainer."});
                out.push_back({"In-game menu", BadgeTone::Info, "This trainer draws its menu inside the game. Press " + g.entry.pluginKey + " there to open it."});
            } else if (g.cheatFile.empty())
                out.push_back({"Trainer missing", BadgeTone::Warn, "The catalog lists a trainer, but its cheat file is not in this copy of Paradox."});
            else if (g.installed && g.build == BuildMatch::NotVerified)
                out.push_back({"Untested game version", BadgeTone::Warn,
                               "Your game's exe is a build the trainer was not verified on. Most cheats usually still work; "
                               "the ones whose signatures are not found are shown as unavailable."});
            else if (g.entry.status == TrainerStatus::Beta)
                out.push_back({"Beta trainer", BadgeTone::Info, "This trainer is new; some cheats may change."});
            else
                out.push_back({"Trainer ready", BadgeTone::Good,
                               g.build == BuildMatch::Verified ? "Verified on your game version." : "The trainer is ready to use."});
            break;
        }
    }
    if (!g.installed) out.push_back({"Not installed", BadgeTone::Muted, "Paradox did not find this game in Steam, Epic Games or GOG."});
    return out;
}

LaunchTarget launchTarget(const LibraryGame& g)
{
    LaunchTarget t;
    if (!g.installed) return t;
    t.description = installSourceName(g.source);
    switch (g.source) {
    case InstallSource::Steam:
        t.kind = LaunchTarget::Kind::Url;
        t.target = L"steam://rungameid/" + std::to_wstring(*g.entry.steam);
        break;
    case InstallSource::Epic:
        t.kind = LaunchTarget::Kind::Url;
        t.target = L"com.epicgames.launcher://apps/" + widen(g.entry.epic) + L"?action=launch&silent=true";
        break;
    case InstallSource::Gog:
    case InstallSource::Manual:
        if (g.exe.empty()) return LaunchTarget{};
        t.kind = LaunchTarget::Kind::Exe;
        t.target = g.exe.wstring();
        t.workDir = g.exe.parent_path();
        break;
    case InstallSource::None: return LaunchTarget{};
    }
    return t;
}

ManualGame manualGameFor(const Catalog& catalog, const std::filesystem::path& exe)
{
    ManualGame m;
    m.exe = exe;
    if (const CatalogEntry* e = catalog.findByProcess(pathToUtf8(exe.filename()))) {
        m.id = e->id;
        m.name = e->name;
    } else {
        m.name = pathToUtf8(exe.stem());
        m.id = "manual-" + safeGameId(m.name);
    }
    return m;
}

bool addManualGame(std::vector<ManualGame>& list, const ManualGame& g)
{
    for (ManualGame& m : list)
        if (m.id == g.id) {
            if (m.exe == g.exe && m.name == g.name) return false;
            m = g;
            return true;
        }
    list.push_back(g);
    return true;
}

// ============================================================================ app settings
std::filesystem::path appSettingsPath(const std::filesystem::path& settingsRoot) { return settingsRoot / L"paradox.ini"; }

bool AppSettings::tipSeen(const std::string& gameId) const
{
    return std::find(tipsSeen.begin(), tipsSeen.end(), gameId) != tipsSeen.end();
}

bool AppSettings::favourite(const std::string& gameId) const
{
    return std::find(favourites.begin(), favourites.end(), gameId) != favourites.end();
}

bool AppSettings::setFavourite(const std::string& gameId, bool on)
{
    if (gameId.empty() || favourite(gameId) == on) return false;
    if (on) favourites.push_back(gameId);
    else std::erase(favourites, gameId);
    return true;
}

namespace {

// "a, b, c" as a list of ids: trimmed, no empty entries, no doubles.
std::vector<std::string> idList(const std::string& value)
{
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= value.size()) {
        size_t end = value.find(',', start);
        if (end == std::string::npos) end = value.size();
        const std::string id = trim(value.substr(start, end - start));
        if (!id.empty() && std::find(out.begin(), out.end(), id) == out.end()) out.push_back(id);
        start = end + 1;
    }
    return out;
}

std::string joinIds(const std::vector<std::string>& ids)
{
    std::string s;
    for (const std::string& id : ids) s += (s.empty() ? "" : ", ") + id;
    return s;
}

}  // namespace

bool loadAppSettings(const std::filesystem::path& file, AppSettings& out, std::string* err)
{
    out = AppSettings{};
    std::error_code ec;
    if (!std::filesystem::exists(file, ec)) return true;
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        if (err) *err = "cannot read " + file.filename().string();
        return false;
    }
    std::string line, section;
    while (std::getline(in, line)) {
        const std::string t = trim(line);
        if (t.empty() || t[0] == ';' || t[0] == '#') continue;
        if (t[0] == '[') {
            section = lower(trim(t.substr(1, t.find(']') == std::string::npos ? std::string::npos : t.find(']') - 1)));
            continue;
        }
        const size_t eq = t.find('=');
        if (eq == std::string::npos || section != "app") continue;
        const std::string key = lower(trim(t.substr(0, eq)));
        std::string value = trim(t.substr(eq + 1));
        if (const size_t sc = value.find(';'); sc != std::string::npos) value = trim(value.substr(0, sc));
        const bool on = value == "1" || lower(value) == "true" || lower(value) == "yes" || lower(value) == "on";
        if (key == "dev") out.dev = on;
        else if (key == "auto_open_trainer") out.autoOpenTrainer = on;
        else if (key == "startup_animation") out.startupAnimation = on;
        else if (key == "background_animation") out.backgroundAnimation = on;
        else if (key == "fit_to_window") out.fitToWindow = on;
        else if (key == "download_covers") out.downloadCovers = on;
        else if (key == "auto_update") out.autoUpdate = on;
        else if (key == "minimize_to_tray") out.minimizeToTray = on;
        else if (key == "close_to_tray") out.closeToTray = on;
        else if (key == "start_with_windows") out.startWithWindows = on;
        else if (key == "start_minimized") out.startMinimized = on;
        else if (key == "hotkey_sounds") out.hotkeySounds = on;
        else if (key == "tips_seen") out.tipsSeen = idList(value);
        else if (key == "favourites") out.favourites = idList(value);
        else if (!key.empty()) out.other.push_back({key, value});
    }
    return true;
}

bool saveAppSettings(const std::filesystem::path& file, const AppSettings& s, std::string* err)
{
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    std::string text = "; Paradox app settings (written by Paradox)\r\n[app]\r\n";
    text += std::string("dev = ") + (s.dev ? "1" : "0") + "\r\n";
    text += std::string("auto_open_trainer = ") + (s.autoOpenTrainer ? "1" : "0") + "\r\n";
    text += std::string("startup_animation = ") + (s.startupAnimation ? "1" : "0") + "\r\n";
    text += std::string("background_animation = ") + (s.backgroundAnimation ? "1" : "0") + "\r\n";
    text += std::string("fit_to_window = ") + (s.fitToWindow ? "1" : "0") + "\r\n";
    text += std::string("download_covers = ") + (s.downloadCovers ? "1" : "0") + "\r\n";
    text += std::string("auto_update = ") + (s.autoUpdate ? "1" : "0") + "\r\n";
    text += std::string("minimize_to_tray = ") + (s.minimizeToTray ? "1" : "0") + "\r\n";
    text += std::string("close_to_tray = ") + (s.closeToTray ? "1" : "0") + "\r\n";
    text += std::string("start_with_windows = ") + (s.startWithWindows ? "1" : "0") + "\r\n";
    text += std::string("start_minimized = ") + (s.startMinimized ? "1" : "0") + "\r\n";
    text += std::string("hotkey_sounds = ") + (s.hotkeySounds ? "1" : "0") + "\r\n";
    text += "tips_seen = " + joinIds(s.tipsSeen) + "\r\n";
    text += "favourites = " + joinIds(s.favourites) + "\r\n";
    for (const auto& [k, v] : s.other) text += k + " = " + v + "\r\n";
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
        if (err) *err = "cannot replace " + file.filename().string();
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

}  // namespace paradox::app
