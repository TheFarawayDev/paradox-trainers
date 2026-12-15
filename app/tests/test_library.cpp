// Library tests (milestone M4): VDF parser, Steam / Epic / GOG detection, the catalog, the library
// model (badges, order, search, launch targets), manual games and app settings.
//
// Detection only ever reads the fixture tree app/tests/data/library (made-up games), or a copy
// of it in the build tree when a test needs exe files; never the machine's real Steam, Epic or
// GOG data. Nothing is launched.
#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>

#include "core/args.h"
#include "core/catalog.h"
#include "core/detect.h"
#include "core/library.h"
#include "core/vdf.h"
#include "paradox/cheatfile.h"
#include "test_framework.h"

using namespace paradox;
using namespace paradox::app;
namespace fs = std::filesystem;

namespace {

fs::path fixture() { return test::repoRoot() / "app" / "tests" / "data" / "library"; }

fs::path scratchDir(const std::string& name)
{
    const auto dir = test::workDir() / "library" / name;
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    return dir;
}

// A minimal PE file: MZ header, e_lfanew, "PE\0\0", TimeDateStamp and SizeOfImage.
void writeFakePe(const fs::path& file, uint32_t timestamp, uint32_t sizeOfImage = 0x400000)
{
    std::string b(0x200, '\0');
    b[0] = 'M';
    b[1] = 'Z';
    auto put = [&](size_t o, uint32_t v) {
        for (int i = 0; i < 4; ++i) b[o + static_cast<size_t>(i)] = static_cast<char>((v >> (8 * i)) & 0xFF);
    };
    put(0x3C, 0x80);
    b[0x80] = 'P';
    b[0x81] = 'E';
    put(0x80 + 8, timestamp);
    put(0x80 + 24 + 56, sizeOfImage);
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream(file, std::ios::binary).write(b.data(), static_cast<std::streamsize>(b.size()));
}

// The fixture tree copied to the build tree, with the game exes the tests need.
fs::path fixtureCopy(const std::string& name)
{
    const fs::path dir = scratchDir(name);
    fs::copy(fixture(), dir, fs::copy_options::recursive);
    writeFakePe(dir / "steam" / "steamapps" / "common" / "Starfall Colony" / "StarfallColony.exe", 0x6A000001);   // a listed build
    writeFakePe(dir / "steam-library2" / "steamapps" / "common" / "Harbor Tycoon" / "Binaries" / "Win64" / "HarborTycoon.exe", 0x6A0000FF);
    writeFakePe(dir / "gog-games" / "Lanternfall" / "Lanternfall.exe", 0x6A000003);
    return dir;
}

DetectSources fixtureSources(const fs::path& root)
{
    DetectSources s;
    s.steamRoot = root / "steam";
    s.epicFile = root / "epic" / "LauncherInstalled.dat";
    s.gogFixture = root / "gog" / "gog_registry.json";
    return s;
}

const LibraryGame* byId(const std::vector<LibraryGame>& games, const std::string& id)
{
    for (const LibraryGame& g : games)
        if (g.entry.id == id) return &g;
    return nullptr;
}

std::vector<std::string> badgeTexts(const LibraryGame& g)
{
    std::vector<std::string> out;
    for (const Badge& b : libraryBadges(g)) out.push_back(b.text);
    return out;
}

std::string join(const std::vector<std::string>& v)
{
    std::string s;
    for (const auto& x : v) s += (s.empty() ? "" : "|") + x;
    return s;
}

}  // namespace

// ------------------------------------------------------------------ VDF
TEST(vdf_parses_blocks_escapes_and_comments)
{
    const char* text =
        "// a comment\n"
        "\"LibraryFolders\"\n"
        "{\n"
        "  \"0\" { \"path\" \"C:\\\\Program Files (x86)\\\\Steam\"  \"apps\" { \"2093410\" \"123\" } }\n"
        "  \"label\" \"say \\\"hi\\\"\\tnow\"   // trailing comment\n"
        "  bare_key bare_value\n"
        "  \"cond\" \"x\" [$WIN32]\n"
        "  \"after\" \"y\"\n"
        "}\n";
    vdf::Node doc;
    vdf::Error err;
    REQUIRE(vdf::parse(text, doc, &err));
    const vdf::Node* top = doc.find("libraryfolders");   // case-insensitive
    REQUIRE(top && top->block);
    const vdf::Node* zero = top->find("0");
    REQUIRE(zero && zero->block);
    CHECK_EQ(zero->get("path"), std::string("C:\\Program Files (x86)\\Steam"));
    REQUIRE(zero->find("apps"));
    CHECK_EQ(zero->find("apps")->get("2093410"), std::string("123"));
    CHECK_EQ(top->get("label"), std::string("say \"hi\"\tnow"));
    CHECK_EQ(top->get("bare_key"), std::string("bare_value"));
    CHECK_EQ(top->get("cond"), std::string("x"));
    CHECK_EQ(top->get("after"), std::string("y"));
    CHECK_EQ(top->get("missing"), std::string());
    CHECK_EQ(top->get("0"), std::string());   // a block has no value
}

TEST(vdf_reports_errors)
{
    vdf::Node doc;
    vdf::Error err;
    CHECK(!vdf::parse("\"a\" { \"b\" \"c\"", doc, &err));
    CHECK_EQ(err.message, std::string("missing '}'"));
    CHECK(!vdf::parse("\"a\" \"unterminated", doc, &err));
    CHECK_EQ(err.message, std::string("unterminated string"));
    CHECK(!vdf::parse("}", doc, &err));
    CHECK(!vdf::parse("\"a\"\n\n", doc, &err));
    CHECK_EQ(err.line, 3);
    CHECK(!vdf::parse("{ }", doc, &err));
    CHECK(vdf::parse("", doc, &err));
    CHECK(doc.children.empty());
    // UTF-8 BOM.
    CHECK(vdf::parse("\xEF\xBB\xBF\"k\" \"v\"", doc, &err));
    CHECK_EQ(doc.get("k"), std::string("v"));
}

// ------------------------------------------------------------------ Steam
TEST(steam_libraries_from_fixture)
{
    std::string err;
    const auto libs = steamLibraries(fixture() / "steam", &err);
    CHECK_EQ(err, std::string());
    REQUIRE(libs.size() == 2);   // the root ("." in the file, listed once) and steam-library2; the missing one is skipped
    CHECK(fs::equivalent(libs[0], fixture() / "steam"));
    CHECK(fs::equivalent(libs[1], fixture() / "steam-library2"));
    CHECK(steamLibraries({}).empty());
    CHECK(steamLibraries(fixture() / "no-such-steam").empty());
}

TEST(steam_old_libraryfolders_format)
{
    const fs::path root = scratchDir("steam-old");
    fs::create_directories(root / "steam" / "steamapps");
    fs::create_directories(root / "lib2");
    test::writeText(root / "steam" / "steamapps" / "libraryfolders.vdf",
                    "\"LibraryFolders\"\n{\n\t\"TimeNextStatsReport\"\t\t\"123\"\n\t\"1\"\t\t\"" + (root / "lib2").generic_string() + "\"\n}\n");
    const auto libs = steamLibraries(root / "steam");
    REQUIRE(libs.size() == 2);
    CHECK(fs::equivalent(libs[1], root / "lib2"));
    // A broken file: the root still counts, and the error is reported.
    test::writeText(root / "steam" / "steamapps" / "libraryfolders.vdf", "\"libraryfolders\" {");
    std::string err;
    CHECK_EQ(steamLibraries(root / "steam", &err).size(), size_t{1});
    CHECK(err.find("libraryfolders.vdf") != std::string::npos);
}

TEST(steam_app_manifests_from_fixture)
{
    const auto libs = steamLibraries(fixture() / "steam");
    const auto sf = findSteamApp(libs, 4100010);
    REQUIRE(sf.has_value());
    CHECK_EQ(sf->name, std::string("Starfall Colony"));
    CHECK(fs::equivalent(sf->installDir, fixture() / "steam" / "steamapps" / "common" / "Starfall Colony"));
    const auto ht = findSteamApp(libs, 4100020);   // in the second library
    REQUIRE(ht.has_value());
    CHECK(fs::equivalent(ht->library, fixture() / "steam-library2"));
    CHECK(!findSteamApp(libs, 4100030).has_value());   // manifest without its folder (uninstalled)
    CHECK(!findSteamApp(libs, 999).has_value());
}

TEST(steam_covers_both_cache_layouts)
{
    const fs::path steam = fixture() / "steam";
    const fs::path flat = steamCover(steam, 4100010);   // <appid>_library_600x900.jpg
    CHECK_EQ(flat.filename().string(), std::string("4100010_library_600x900.jpg"));
    const fs::path hashed = steamCover(steam, 4100020);   // <appid>\<hash>\library_600x900.jpg
    CHECK_EQ(hashed.parent_path().filename().string(), std::string("a1b2c3d4"));
    CHECK(steamCover(steam, 2093410).empty());   // none: the UI draws a placeholder
    CHECK(steamCover({}, 4100010).empty());
    // <appid>\library_600x900.jpg directly in the app folder.
    const fs::path root = scratchDir("covers");
    fs::create_directories(root / "appcache" / "librarycache" / "77");
    test::writeText(root / "appcache" / "librarycache" / "77" / "library_600x900.jpg", "x");
    CHECK_EQ(steamCover(root, 77).parent_path().filename().string(), std::string("77"));
}

// ------------------------------------------------------------------ Epic and GOG
TEST(epic_launcher_installed_fixture)
{
    std::string err;
    const auto apps = readEpicInstalled(fixture() / "epic" / "LauncherInstalled.dat", &err);
    CHECK_EQ(err, std::string());
    REQUIRE(apps.size() == 1);   // the second entry's folder does not exist
    CHECK_EQ(apps[0].appName, std::string("Ironpeak"));
    CHECK(fs::equivalent(apps[0].installDir, fixture() / "epic-games" / "Ironpeak Rally"));
    CHECK(findEpicApp(apps, "ironpeak") != nullptr);   // AppName, case-insensitive
    CHECK(findEpicApp(apps, "Removed") == nullptr);
    CHECK(findEpicApp(apps, "") == nullptr);
    CHECK(readEpicInstalled(fixture() / "epic" / "missing.dat", &err).empty());
    const fs::path bad = scratchDir("epic") / "LauncherInstalled.dat";
    test::writeText(bad, "{ not json");
    CHECK(readEpicInstalled(bad, &err).empty());
    CHECK(!err.empty());
}

TEST(gog_registry_fixture)
{
    std::string err;
    const auto apps = readGogFixture(fixture() / "gog" / "gog_registry.json", &err);
    CHECK_EQ(err, std::string());
    REQUIRE(apps.size() == 1);
    CHECK_EQ(apps[0].id, std::string("1400000001"));
    CHECK_EQ(apps[0].name, std::string("Lanternfall"));
    CHECK(fs::equivalent(apps[0].dir, fixture() / "gog-games" / "Lanternfall"));
    CHECK_EQ(apps[0].exe.filename().string(), std::string("Lanternfall.exe"));
    CHECK(findGogApp(apps, 1400000001) != nullptr);
    CHECK(findGogApp(apps, 1) == nullptr);
}

// ------------------------------------------------------------------ catalog
TEST(catalog_fixture_loads)
{
    Catalog c;
    std::string err;
    REQUIRE(loadCatalog(fixture() / "games" / "catalog.json", c, &err));
    CHECK_EQ(c.format, 1);
    CHECK_EQ(c.games.size(), size_t{8});
    CHECK(c.warnings.empty());
    const CatalogEntry* sr = c.find("supremeruler2030");
    REQUIRE(sr);
    CHECK(sr->status == TrainerStatus::Ready);
    CHECK(sr->steam && *sr->steam == 2093410);
    CHECK(sr->path.empty());
    CHECK(c.cheatFile(*sr).empty());
    // An in-game trainer: a DLL relative to the content root, and the key that opens its menu.
    CHECK_EQ(sr->plugin, std::string("games/supremeruler2030/plugin.placeholder"));
    CHECK_EQ(sr->pluginKey, std::string("Insert"));
    CHECK(fs::exists(c.pluginFile(*sr)));
    CHECK(c.find("moonwake") && c.find("moonwake")->plugin.empty() && c.pluginFile(*c.find("moonwake")).empty());
    CHECK_EQ(sr->cheats, 26);
    const CatalogEntry* sf = c.find("starfall-colony");
    REQUIRE(sf);
    CHECK(fs::equivalent(c.cheatFile(*sf), fixture() / "games" / "starfall-colony" / "trainer.json"));
    CHECK_EQ(sf->cheats, 5);
    CHECK_EQ(sf->cheatNames.size(), size_t{5});
    CHECK(c.find("ironpeak-rally")->epic == "Ironpeak");
    CHECK(c.find("dev-sandbox")->hidden);
    CHECK(c.findByProcess("starfallcolony.EXE") == sf);
    CHECK(c.findByProcess("nothing.exe") == nullptr);
}

TEST(catalog_fixture_cheat_files_are_valid)
{
    Catalog c;
    REQUIRE(loadCatalog(fixture() / "games" / "catalog.json", c));
    int files = 0;
    for (const CatalogEntry& e : c.games) {
        const fs::path f = c.cheatFile(e);
        if (f.empty()) continue;
        ++files;
        const LoadResult r = loadCheatFile(f);
        for (const Problem& p : r.problems) CHECK_MSG(!p.isError(), e.id + ": " + p.str());
    }
    CHECK_EQ(files, 6);
}

TEST(catalog_repository_file)
{
    Catalog c;
    std::string err;
    REQUIRE(loadCatalog(test::repoRoot() / "games" / "catalog.json", c, &err));
    const CatalogEntry* tt = c.find("test-target");
    REQUIRE(tt);
    CHECK(tt->hidden);
    CHECK(fs::exists(c.cheatFile(*tt)));
    const CatalogEntry* sr = c.find("supremeruler2030");
    REQUIRE(sr);
    CHECK(sr->status == TrainerStatus::Ready);    // an in-game trainer the app loads itself
    CHECK_EQ(sr->plugin, std::string("games/supremeruler2030/Paradox.dll"));
    CHECK_EQ(sr->pluginKey, std::string("Insert"));
    CHECK(!sr->hidden);
    CHECK_EQ(sr->multiplayer, std::string("plugin"));
    // The demo cheat file with its x_catalog block still passes the engine's validation.
    const LoadResult r = loadCheatFile(c.cheatFile(*tt));
    CHECK(r.ok());
    CHECK_EQ(r.warningCount(), size_t{0});
}

TEST(catalog_rejects_and_skips)
{
    Catalog c;
    std::string err;
    CHECK(!parseCatalog("{ \"format\": 2, \"games\": [] }", c, &err));
    CHECK(err.find("format") != std::string::npos);
    CHECK(!parseCatalog("[1]", c, &err));
    CHECK(!parseCatalog("{", c, &err));
    REQUIRE(parseCatalog(R"({ "format": 1, "updated": "2026-01-01", "games": [
        { "id": "a", "name": "A", "process": "a.exe", "status": "ready", "stores": { "steam": 5, "epic": null, "gog": null } },
        { "id": "b", "name": "B", "process": "b.exe", "status": "someday" },
        { "id": "", "name": "No id", "status": "ready" },
        { "id": "a", "name": "Again", "status": "ready" },
        3 ] })",
                         c, &err));
    CHECK_EQ(c.games.size(), size_t{1});
    CHECK_EQ(c.warnings.size(), size_t{4});
    CHECK(c.games[0].steam && *c.games[0].steam == 5);
    CHECK(!c.games[0].gog);
    CHECK(c.games[0].epic.empty());
}

// ------------------------------------------------------------------ the library model
TEST(library_from_fixtures)
{
    const fs::path root = fixtureCopy("model");
    Catalog c;
    REQUIRE(loadCatalog(root / "games" / "catalog.json", c));
    const Detected d = detectInstalled(fixtureSources(root), root / "settings" / "library.json");
    CHECK(d.problems.empty());
    const std::vector<LibraryGame> games = buildLibrary(c, d, false);

    std::vector<std::string> order;
    for (const LibraryGame& g : games) order.push_back(g.entry.id);
    // Installed first (by name), then not installed with a trainer, then planned.
    CHECK_EQ(join(order), std::string("harbor-tycoon|ironpeak-rally|lanternfall|starfall-colony|supremeruler2030|moonwake|quiet-orbit"));

    const LibraryGame* sf = byId(games, "starfall-colony");
    REQUIRE(sf);
    CHECK(sf->installed);
    CHECK(sf->source == InstallSource::Steam);
    CHECK(sf->build == BuildMatch::Verified);
    CHECK_EQ(sf->buildLabel, std::string("1.4.2"));
    CHECK(sf->hasTrainer());
    CHECK_EQ(sf->cover.filename().string(), std::string("4100010_library_600x900.jpg"));
    CHECK_EQ(join(badgeTexts(*sf)), std::string("Trainer ready"));

    const LibraryGame* ht = byId(games, "harbor-tycoon");
    REQUIRE(ht);
    CHECK(ht->build == BuildMatch::NotVerified);   // exe found in Binaries\Win64, unknown build
    CHECK_EQ(ht->exe.filename().string(), std::string("HarborTycoon.exe"));
    CHECK_EQ(ht->exeTimestamp, uint32_t{0x6A0000FF});
    CHECK_EQ(join(badgeTexts(*ht)), std::string("Untested game version"));

    const LibraryGame* sr = byId(games, "supremeruler2030");
    REQUIRE(sr);
    CHECK(sr->installed);
    CHECK(!sr->hasTrainer());   // not an engine trainer:
    CHECK(sr->isPlugin());      // an in-game one, and its file is in the fixture
    CHECK(sr->hasPlugin());
    CHECK(sr->usable());
    CHECK(sr->cover.empty());
    CHECK_EQ(join(badgeTexts(*sr)), std::string("Trainer ready|In-game menu"));
    {
        LibraryGame missing = *sr;   // the same entry in a copy of Paradox without the DLL
        missing.pluginDll.clear();
        CHECK(!missing.hasPlugin() && !missing.usable());
        CHECK_EQ(join(badgeTexts(missing)), std::string("Trainer missing|In-game menu"));
    }

    const LibraryGame* ir = byId(games, "ironpeak-rally");
    REQUIRE(ir);
    CHECK(ir->source == InstallSource::Epic);
    CHECK(ir->build == BuildMatch::Unknown);   // no exe in the fixture folder
    CHECK_EQ(join(badgeTexts(*ir)), std::string("Beta trainer"));

    const LibraryGame* lf = byId(games, "lanternfall");
    REQUIRE(lf);
    CHECK(lf->source == InstallSource::Gog);
    CHECK_EQ(lf->exe.filename().string(), std::string("Lanternfall.exe"));

    CHECK_EQ(join(badgeTexts(*byId(games, "moonwake"))), std::string("Trainer ready|Not installed"));
    CHECK_EQ(join(badgeTexts(*byId(games, "quiet-orbit"))), std::string("Planned|Not installed"));
    CHECK(byId(games, "dev-sandbox") == nullptr);   // hidden

    // Dev mode shows hidden entries.
    const auto dev = buildLibrary(c, d, true);
    CHECK_EQ(dev.size(), games.size() + 1);
    CHECK(byId(dev, "dev-sandbox") != nullptr);

    // Without any detection nothing is installed, and the order is by trainer, then name.
    const auto none = buildLibrary(c, Detected{}, false);
    CHECK(std::none_of(none.begin(), none.end(), [](const LibraryGame& g) { return g.installed; }));
    CHECK_EQ(none.back().entry.id, std::string("quiet-orbit"));
}

TEST(library_owned_only)
{
    const fs::path root = fixtureCopy("owned");
    Catalog c;
    REQUIRE(loadCatalog(root / "games" / "catalog.json", c));
    const auto games = buildLibrary(c, detectInstalled(fixtureSources(root), {}), true);
    size_t owned = 0;
    for (const LibraryGame& g : games) {
        if (!ownedInLibrary(g, false)) {
            CHECK(!g.installed);
            continue;
        }
        ++owned;
        CHECK(g.installed);
    }
    CHECK(owned > 0);
    CHECK(owned < games.size());   // the fixture has catalog games that are not installed
    // Developer mode adds the hidden developer entry, installed or not.
    const LibraryGame* sandbox = byId(games, "dev-sandbox");
    REQUIRE(sandbox != nullptr);
    CHECK(ownedInLibrary(*sandbox, true));
    CHECK(!ownedInLibrary(*sandbox, false) || sandbox->installed);
    // Nothing detected: nothing in the grid.
    const auto none = buildLibrary(c, Detected{}, false);
    CHECK(std::none_of(none.begin(), none.end(), [](const LibraryGame& g) { return ownedInLibrary(g, false); }));
    CHECK(trainerCount(c) > 0);
}

TEST(library_launch_targets)
{
    const fs::path root = fixtureCopy("launch");
    Catalog c;
    REQUIRE(loadCatalog(root / "games" / "catalog.json", c));
    const auto games = buildLibrary(c, detectInstalled(fixtureSources(root), {}), false);
    const LaunchTarget st = launchTarget(*byId(games, "starfall-colony"));
    CHECK(st.kind == LaunchTarget::Kind::Url);
    CHECK(st.target == L"steam://rungameid/4100010");
    CHECK_EQ(st.description, std::string("Steam"));
    const LaunchTarget ep = launchTarget(*byId(games, "ironpeak-rally"));
    CHECK(ep.kind == LaunchTarget::Kind::Url);
    CHECK(ep.target == L"com.epicgames.launcher://apps/Ironpeak?action=launch&silent=true");
    const LaunchTarget gog = launchTarget(*byId(games, "lanternfall"));
    CHECK(gog.kind == LaunchTarget::Kind::Exe);
    CHECK(fs::path(gog.target).filename() == fs::path(L"Lanternfall.exe"));
    CHECK(fs::equivalent(gog.workDir, root / "gog-games" / "Lanternfall"));
    CHECK(launchTarget(*byId(games, "moonwake")).kind == LaunchTarget::Kind::None);
}

TEST(library_sort_and_search)
{
    std::vector<LibraryGame> v(4);
    v[0].entry.name = "zeta";
    v[0].entry.id = "z";
    v[0].inCatalog = true;
    v[1].entry.name = "Alpha";
    v[1].entry.id = "a";
    v[1].inCatalog = true;
    v[1].entry.status = TrainerStatus::Planned;
    v[2].entry.name = "beta";
    v[2].entry.id = "b";
    v[2].inCatalog = true;
    v[2].installed = true;
    v[3].entry.name = "Mid";
    v[3].entry.id = "m";
    v[3].entry.process = "MidGame.exe";
    v[3].inCatalog = true;
    sortLibrary(v);
    CHECK_EQ(v[0].entry.id, std::string("b"));   // installed
    CHECK_EQ(v[1].entry.id, std::string("m"));   // trainer, by name (case-insensitive)
    CHECK_EQ(v[2].entry.id, std::string("z"));
    CHECK_EQ(v[3].entry.id, std::string("a"));   // planned last

    CHECK(matchesSearch(v[1], ""));
    CHECK(matchesSearch(v[1], "  "));
    CHECK(matchesSearch(v[1], "MID"));
    CHECK(matchesSearch(v[1], "midgame"));   // process
    CHECK(matchesSearch(v[1], " m "));       // trimmed, id
    CHECK(!matchesSearch(v[1], "zzz"));
}

TEST(library_favourites_first)
{
    // The usual order: installed, then with a trainer, then by name.
    std::vector<LibraryGame> v(5);
    const char* ids[5] = {"e", "d", "c", "b", "a"};
    const char* names[5] = {"Echo", "Delta", "Charlie", "Bravo", "Alpha"};
    for (size_t i = 0; i < v.size(); ++i) {
        v[i].entry.id = ids[i];
        v[i].entry.name = names[i];
        v[i].inCatalog = true;
        v[i].installed = true;
    }
    sortLibrary(v);
    auto order = [&] {
        std::string s;
        for (const LibraryGame& g : v) s += g.entry.id;
        return s;
    };
    CHECK_EQ(order(), std::string("abcde"));

    // No favourites: nothing moves.
    favouritesFirst(v, {});
    CHECK_EQ(order(), std::string("abcde"));
    // Favourites come first; among themselves and among the rest the usual order stays, whatever
    // order they were chosen in. An id that is not in the library changes nothing.
    favouritesFirst(v, {"d", "b", "not-here"});
    CHECK_EQ(order(), std::string("bdace"));
    // Taking one out again: sort as usual, then move the favourites that are left.
    sortLibrary(v);
    favouritesFirst(v, {"d"});
    CHECK_EQ(order(), std::string("dabce"));
    // A favourite that is not installed still comes before the installed games.
    v[4].installed = false;   // "e"
    sortLibrary(v);
    favouritesFirst(v, {"e"});
    CHECK_EQ(order(), std::string("eabcd"));
}

// ------------------------------------------------------------------ manual games
TEST(manual_games_persist)
{
    const fs::path dir = scratchDir("manual");
    const fs::path file = manualGamesPath(dir / "settings");
    CHECK(file.filename() == fs::path(L"library.json"));
    std::vector<ManualGame> list;
    std::string err;
    CHECK(loadManualGames(file, list, &err));   // missing file: empty, no error
    CHECK(list.empty());

    ManualGame a;
    a.id = "manual-cafe";
    a.name = "Caf\xC3\xA9 \"Quotes\" Game";
    a.exe = dir / L"Games Folder" / L"Caf\u00e9.exe";
    ManualGame b;
    b.id = "starfall-colony";
    b.name = "Starfall Colony";
    b.exe = dir / "sf" / "StarfallColony.exe";
    CHECK(addManualGame(list, a));
    CHECK(addManualGame(list, b));
    CHECK(!addManualGame(list, b));   // unchanged
    b.exe = dir / "sf2" / "StarfallColony.exe";
    CHECK(addManualGame(list, b));    // replaced, same id
    CHECK_EQ(list.size(), size_t{2});
    REQUIRE(saveManualGames(file, list, &err));

    std::vector<ManualGame> back;
    REQUIRE(loadManualGames(file, back, &err));
    REQUIRE(back.size() == 2);
    CHECK_EQ(back[0].name, a.name);
    CHECK(back[0].exe == a.exe);
    CHECK(back[1].exe == b.exe);
    CHECK(!fs::exists(fs::path(file) += L".tmp"));

    test::writeText(file, "{ broken");
    CHECK(!loadManualGames(file, back, &err));
    CHECK(!err.empty());
}

TEST(manual_games_in_the_library)
{
    const fs::path root = fixtureCopy("manual-lib");
    Catalog c;
    REQUIRE(loadCatalog(root / "games" / "catalog.json", c));
    // An exe whose name matches a catalog process joins that entry; any other exe is a game of its own.
    writeFakePe(root / "elsewhere" / "Moonwake.exe", 0x11111111);
    writeFakePe(root / "elsewhere" / "Puzzle Box.exe", 0x22222222);
    const ManualGame moon = manualGameFor(c, root / "elsewhere" / "moonwake.EXE");
    CHECK_EQ(moon.id, std::string("moonwake"));
    CHECK_EQ(moon.name, std::string("Moonwake"));
    const ManualGame puzzle = manualGameFor(c, root / "elsewhere" / "Puzzle Box.exe");
    CHECK_EQ(puzzle.id, std::string("manual-puzzle_box"));
    CHECK_EQ(puzzle.name, std::string("Puzzle Box"));
    const ManualGame gone = manualGameFor(c, root / "elsewhere" / "Deleted.exe");

    const fs::path file = manualGamesPath(root / "settings");
    REQUIRE(saveManualGames(file, {moon, puzzle, gone}));
    DetectSources none;
    none.steam = none.epic = none.gog = false;
    const auto games = buildLibrary(c, detectInstalled(none, file), false);

    const LibraryGame* mw = byId(games, "moonwake");
    REQUIRE(mw);
    CHECK(mw->installed);
    CHECK(mw->manual);
    CHECK(mw->source == InstallSource::Manual);
    CHECK(mw->hasTrainer());
    CHECK(launchTarget(*mw).kind == LaunchTarget::Kind::Exe);

    const LibraryGame* pb = byId(games, "manual-puzzle_box");
    REQUIRE(pb);
    CHECK(!pb->inCatalog);
    CHECK(pb->installed);
    CHECK(!pb->hasTrainer());
    CHECK_EQ(join(badgeTexts(*pb)), std::string("No trainer yet"));

    const LibraryGame* dl = byId(games, "manual-deleted");
    REQUIRE(dl);
    CHECK(!dl->installed);
    CHECK_EQ(join(badgeTexts(*dl)), std::string("No trainer yet|Not installed"));
    // Installed games first: Moonwake, Puzzle Box.
    CHECK_EQ(games[0].entry.id, std::string("moonwake"));
    CHECK_EQ(games[1].entry.id, std::string("manual-puzzle_box"));
}

// A cheat file whose signatures are matched in a DLL (game.module) lists that DLL's builds, so the
// library compares the DLL beside the exe and not the exe.
TEST(library_build_check_uses_the_module)
{
    const fs::path root = fixtureCopy("module-build");
    const fs::path cheats = root / "games" / "moonwake" / "trainer.json";
    std::string text = test::readText(cheats);
    const std::string from = "\"module\": \"Moonwake.exe\"", fromBuilds = "\"builds\": []";
    REQUIRE(text.find(from) != std::string::npos);
    REQUIRE(text.find(fromBuilds) != std::string::npos);
    text.replace(text.find(from), from.size(), "\"module\": \"GameCode.dll\"");
    text.replace(text.find(fromBuilds), fromBuilds.size(),
                 "\"builds\": [ { \"label\": \"build 7\", \"pe_timestamp\": \"0x6A0000AA\", \"size_of_image\": \"0x400000\" } ]");
    test::writeText(cheats, text);
    CHECK_EQ(readTrainerModule(cheats), std::string("GameCode.dll"));
    CHECK_EQ(readTrainerModule(root / "games" / "starfall-colony" / "trainer.json"), std::string("StarfallColony.exe"));
    CHECK(readTrainerModule(root / "games" / "missing" / "trainer.json").empty());

    Catalog c;
    REQUIRE(loadCatalog(root / "games" / "catalog.json", c));
    // The exe carries the listed timestamp and the DLL does not: only the DLL counts.
    writeFakePe(root / "elsewhere" / "Moonwake.exe", 0x6A0000AA);
    const fs::path file = manualGamesPath(root / "settings");
    REQUIRE(saveManualGames(file, {manualGameFor(c, root / "elsewhere" / "Moonwake.exe")}));
    DetectSources none;
    none.steam = none.epic = none.gog = false;
    auto moonwake = [&]() {
        const auto games = buildLibrary(c, detectInstalled(none, file), false);
        const LibraryGame* g = byId(games, "moonwake");
        return g ? *g : LibraryGame{};
    };
    LibraryGame g = moonwake();
    CHECK(g.installed);
    CHECK(g.build == BuildMatch::Unknown);   // no DLL beside the exe: no claim either way

    writeFakePe(root / "elsewhere" / "GameCode.dll", 0x6A0000BB);
    g = moonwake();
    CHECK(g.build == BuildMatch::NotVerified);
    CHECK_EQ(g.exeTimestamp, uint32_t{0x6A0000BB});

    writeFakePe(root / "elsewhere" / "gamecode.DLL", 0x6A0000AA);   // the same file: names ignore case
    g = moonwake();
    CHECK(g.build == BuildMatch::Verified);
    CHECK_EQ(g.buildLabel, std::string("build 7"));
    CHECK_EQ(g.exeTimestamp, uint32_t{0x6A0000AA});
}

// ------------------------------------------------------------------ exe files and settings
TEST(pe_info_and_find_exe)
{
    const fs::path dir = scratchDir("pe");
    writeFakePe(dir / "a" / "b" / "c" / "Deep.exe", 0x12345678, 0x9000);
    const auto pe = readPeInfo(dir / "a" / "b" / "c" / "Deep.exe");
    REQUIRE(pe.has_value());
    CHECK_EQ(pe->timestamp, uint32_t{0x12345678});
    CHECK_EQ(pe->sizeOfImage, uint32_t{0x9000});
    test::writeText(dir / "text.exe", "not a program");
    CHECK(!readPeInfo(dir / "text.exe").has_value());
    CHECK(!readPeInfo(dir / "missing.exe").has_value());
    CHECK(findExe(dir, "deep.EXE", 3).filename() == fs::path(L"Deep.exe"));
    CHECK(findExe(dir, "Deep.exe", 2).empty());   // three levels down
    CHECK(findExe(dir, "", 3).empty());
    // The real Paradox test target is a PE file too.
    if (const fs::path t = test::targetExe(); !t.empty()) CHECK(readPeInfo(t).has_value());
}

TEST(app_settings_dev_flag)
{
    const fs::path file = appSettingsPath(scratchDir("appsettings"));
    AppSettings s;
    CHECK(loadAppSettings(file, s));
    CHECK(!s.dev);
    test::writeText(file, "; x\r\n[other]\r\ndev = 1\r\n[APP]\r\ndev = yes ; comment\r\ntheme = navy\r\n");
    REQUIRE(loadAppSettings(file, s));
    CHECK(s.dev);
    REQUIRE(s.other.size() == 1);
    CHECK_EQ(s.other[0].second, std::string("navy"));
    s.dev = false;
    REQUIRE(saveAppSettings(file, s));
    AppSettings back;
    REQUIRE(loadAppSettings(file, back));
    CHECK(!back.dev);
    CHECK_EQ(back.other.size(), size_t{1});
}

TEST(app_settings_favourites_and_sounds)
{
    const fs::path file = appSettingsPath(scratchDir("appsettings-favourites"));
    AppSettings s;
    REQUIRE(loadAppSettings(file, s));
    CHECK(s.hotkeySounds);            // on unless the user turns it off
    CHECK(s.favourites.empty());
    CHECK(!s.favourite("moonwake"));

    CHECK(s.setFavourite("moonwake", true));
    CHECK(s.setFavourite("dirttown", true));
    CHECK(!s.setFavourite("moonwake", true));    // already a favourite
    CHECK(!s.setFavourite("starfall", false));   // was not one
    CHECK(!s.setFavourite("", true));
    s.hotkeySounds = false;
    s.tipsSeen = {"moonwake"};
    s.other.push_back({"theme", "navy"});
    REQUIRE(saveAppSettings(file, s));
    const std::string text = test::readText(file);
    CHECK(text.find("hotkey_sounds = 0\r\n") != std::string::npos);
    CHECK(text.find("favourites = moonwake, dirttown\r\n") != std::string::npos);

    AppSettings back;
    REQUIRE(loadAppSettings(file, back));
    CHECK(!back.hotkeySounds);
    CHECK(back.favourites == (std::vector<std::string>{"moonwake", "dirttown"}));   // in the order chosen
    CHECK(back.favourite("dirttown"));
    CHECK(back.tipsSeen == std::vector<std::string>{"moonwake"});
    REQUIRE(back.other.size() == 1);   // keys Paradox does not know are still kept
    CHECK_EQ(back.other[0].first, std::string("theme"));

    CHECK(back.setFavourite("moonwake", false));
    back.hotkeySounds = true;
    REQUIRE(saveAppSettings(file, back));
    AppSettings again;
    REQUIRE(loadAppSettings(file, again));
    CHECK(again.hotkeySounds);
    CHECK(again.favourites == std::vector<std::string>{"dirttown"});

    // A file from before these settings, or edited by hand.
    test::writeText(file, "[app]\r\ndev = 0\r\nfavourites =  a , b,, a ; mine\r\n");
    AppSettings hand;
    REQUIRE(loadAppSettings(file, hand));
    CHECK(hand.hotkeySounds);
    CHECK(hand.favourites == (std::vector<std::string>{"a", "b"}));
    CHECK(hand.other.empty());
}

TEST(args_library_options)
{
    const AppArgs a = parseArgs({L"--catalog", L"c.json", L"--dev", L"--steam-root", L"s", L"--epic-file", L"e.dat", L"--gog-file", L"g.json",
                                 L"--screenshot", L"o.png", L"--page", L"game:moonwake", L"--search", L"moon"});
    CHECK_EQ(a.error, std::string());
    CHECK(a.catalog == L"c.json");
    CHECK(a.dev);
    CHECK(a.steamRoot == L"s");
    CHECK(a.epicFile == L"e.dat");
    CHECK(a.gogFile == L"g.json");
    CHECK_EQ(a.page, std::string("game:moonwake"));
    CHECK_EQ(a.search, std::string("moon"));
    CHECK(a.cheatFile.empty());
    CHECK(!parseArgs({L"--page", L"nowhere"}).error.empty());
    CHECK(parseArgs({L"--no-detect"}).noDetect);
    CHECK_EQ(parseArgs({L"--page", L"credits"}).error, std::string());
    // Harness: a click on a cheat's pin and on a game's star.
    const AppArgs p = parseArgs({L"--screenshot", L"o.png", L"--pin", L"god", L"--pin", L"gold", L"--favourite", L"moonwake"});
    CHECK_EQ(p.error, std::string());
    CHECK(p.pins == (std::vector<std::string>{"god", "gold"}));
    CHECK(p.favourites == std::vector<std::string>{"moonwake"});
}
