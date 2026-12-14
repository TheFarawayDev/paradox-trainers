// Paradox app: the trainer catalog (games/catalog.json, written by tools/catalog/build_catalog.py).
//
//   { "format": 1, "updated": "YYYY-MM-DD", "games": [ { "id", "name", "process",
//     "stores": {"steam": 123|null, "epic": "id"|null, "gog": 123|null},
//     "trainer": {"version", "updated", "author", "cheats", "categories", "multiplayer"},
//     "path": "games/<id>/trainer.json"|null, "status": "ready|beta|legacy|planned",
//     "hidden": bool, "summary": "...", "cheat_names": [...],
//     "plugin": {"file": "games/<id>/Trainer.dll", "menu_key": "Insert"} (only in-game trainers) } ] }
//
// "path" and "plugin.file" are relative to the content root, the folder that holds games/ (the catalog's
// grandparent folder). The app looks for <exe dir>\games\catalog.json unless --catalog is given.
#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace paradox::app {

enum class TrainerStatus : uint8_t { Ready, Beta, Legacy, Planned };
const char* trainerStatusName(TrainerStatus s);   // "ready", "beta", "legacy", "planned"

struct CatalogEntry {
    std::string id, name, process;
    std::optional<int64_t> steam, gog;
    std::string epic;                       // "" = none
    std::string version, updated, author, multiplayer;
    int cheats = 0, categories = 0;
    std::string path;                       // "" = no cheat file (null)
    // An in-game trainer: a DLL that Paradox loads into the game, with its own menu there.
    std::string plugin;                     // "" = not an in-game trainer
    std::string pluginKey;                  // the key that opens its menu in the game ("Insert")
    TrainerStatus status = TrainerStatus::Ready;
    bool hidden = false;
    std::string summary;
    std::vector<std::string> cheatNames;
};

struct Catalog {
    std::filesystem::path file;             // where it was loaded from
    int format = 0;
    std::string updated;
    std::vector<CatalogEntry> games;
    std::vector<std::string> warnings;      // entries that were skipped, and why

    // The folder that "path" values are relative to (the catalog's grandparent folder).
    std::filesystem::path contentRoot() const;
    // Absolute path of an entry's cheat file ("" when it has none).
    std::filesystem::path cheatFile(const CatalogEntry& e) const;
    // Absolute path of an entry's in-game trainer DLL ("" when it has none).
    std::filesystem::path pluginFile(const CatalogEntry& e) const;
    const CatalogEntry* find(std::string_view id) const;
    // The entry whose process is this exe file name (case-insensitive), or null.
    const CatalogEntry* findByProcess(std::string_view exeName) const;
};

// Parses catalog text. False (with 'err') when it is not a format 1 catalog; bad entries are
// skipped and listed in out.warnings.
bool parseCatalog(std::string_view text, Catalog& out, std::string* err = nullptr);
bool loadCatalog(const std::filesystem::path& file, Catalog& out, std::string* err = nullptr);
// <folder of Paradox.exe>\games\catalog.json
std::filesystem::path defaultCatalogPath();

}  // namespace paradox::app
