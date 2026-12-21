// Paradox engine: cheat files (trainer.json, format 1; docs/platform/CHEAT_FILE.md is the spec).
//
//   paradox::LoadResult r = paradox::loadCheatFile(L"games/x/trainer.json");
//   for (const paradox::Problem& p : r.problems) puts(p.str().c_str());   // "error: cheat god: requires itself"
//   if (r.ok()) { const paradox::CheatFile& cf = r.file; ... }
//
// Validation applies the same rules, in the same order and with the same messages, as
// 'paradox-re cheats check' (tools/paradox-re/paradox_re/cheatfile.py: validate_structure +
// validate), without the parts that need an exe or a running game. Problem::where uses the same
// locations: "top level", "game", "game.builds[0]", "trainer", "signatures", "value <name>",
// "category <id>" (or "categories[i]"), "cheat <id>" (or "cheats[i]"), "cheat <id> option <n>".
#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "paradox/expr.h"
#include "paradox/json.h"
#include "paradox/sigs.h"
#include "paradox/types.h"

namespace paradox {

constexpr int kCheatFileFormat = 1;

struct Problem {
    enum class Level : uint8_t { Error, Warning };
    Level level = Level::Error;
    std::string where;
    std::string message;
    bool isError() const { return level == Level::Error; }
    std::string str() const;   // "error: cheat god: requires itself" (no "where: " when empty)
};

enum class Control : uint8_t { Toggle, Number, Slider, Button, Select };
enum class Action : uint8_t { Freeze, Set, Bits, Patch, Multiply, Add, Plugin };
enum class Multiplayer : uint8_t { Blocked, Local, Plugin };
const char* controlName(Control c);
const char* actionName(Action a);
const char* multiplayerName(Multiplayer m);

struct GameBuild {
    std::string label;
    uint32_t peTimestamp = 0;
    uint32_t sizeOfImage = 0;
};

struct GameInfo {
    std::string id, name, process, module;   // module defaults to process
    std::optional<int64_t> steamAppId, gogId;
    std::string epicId;
    std::vector<GameBuild> builds;
};

struct TrainerInfo {
    std::string version, author, updated;
    Multiplayer multiplayer = Multiplayer::Blocked;
    std::string plugin;   // empty = none
};

struct ValueDef {
    std::string name;
    ValueType type = ValueType::I32;
    std::string address;   // expression text
    Expr expr;             // parsed
};

struct Category {
    std::string id, name;
};

// The one set of categories every trainer uses, in menu order:
//   player "Player", money "Money and resources", items "Items and equipment",
//   units "Units and vehicles", world "World", game "Game"
// A cheat file's "categories" lists the ones it has cheats for, with exactly these ids and names,
// in this order; the loader reports anything else as an error. A UI can key icons on the id.
struct StandardCategory {
    const char* id;
    const char* name;
};
const std::vector<StandardCategory>& standardCategories();
// Position of an id in standardCategories(), or -1 when it is not a standard category.
int standardCategoryIndex(std::string_view id);

struct SelectOption {
    std::string name;
    json::Value value;   // a JSON number
};

// One piece of a code cave written in a cheat file (a patch with "cave", CHEAT_FILE.md): a byte,
// a rel32 to the patch site plus n, a rel32 to the cave's data slot, or the byte found at site + n
// (for bytes the "original" leaves open with ??).
inline constexpr int kCaveMinSteal = 5;     // the jump to the cave
inline constexpr int kCaveMaxSteal = 32;
inline constexpr int kCaveMaxCode = 512;    // bytes of cave code a cheat file may write
struct CaveToken {
    enum class Kind : uint8_t { Byte, Site, Slot, SiteByte };
    Kind kind = Kind::Byte;
    int64_t n = 0;   // the byte, or the offset from the site
};

struct Cheat {
    std::string id, name, category, description, warning, hotkey;
    Control control = Control::Toggle;
    Action action = Action::Set;
    std::vector<std::string> requiredCheats;   // "requires"
    std::string partOf;                 // "part_of": the toggle this one follows; it has no row of its own
    std::string value;                  // value name (all actions but patch and plugin)
    // Numbers as written in the file (JSON numbers; absent = null).
    json::Value to, on, off, min, max, step, amount;
    uint64_t mask = 0;
    std::string site;                   // patch: signature name
    std::vector<uint8_t> bytes, original;
    std::vector<bool> originalAny;      // per byte of 'original': ?? (any byte; patches with "cave" only)
    std::vector<CaveToken> cave;        // patch with a code cave ("cave"); then 'bytes' is empty and
                                        // 'value' (optional) is the pointer the engine keeps in the slot
    std::vector<SelectOption> options;
    std::string pluginCommand;
    json::Value args;                   // plugin args (null when absent)
    bool hasArgs = false;
};

struct CheatFile {
    std::filesystem::path path;          // the trainer.json
    std::filesystem::path sigsPath;      // resolved "signatures" path
    int format = 0;
    GameInfo game;
    TrainerInfo trainer;
    std::string signatures;              // as written
    std::vector<ValueDef> values;        // file order
    std::vector<Category> categories;
    std::vector<Cheat> cheats;
    SigsFile sigs;                       // loaded "signatures" file
    json::Value doc;                     // the parsed document (x_ keys included)

    const ValueDef* findValue(std::string_view name) const;
    const Cheat* findCheat(std::string_view id) const;
    const Category* findCategory(std::string_view id) const;
    const std::string& moduleName() const { return game.module.empty() ? game.process : game.module; }
};

struct LoadResult {
    CheatFile file;                  // filled as far as the document allows
    std::vector<Problem> problems;   // errors and warnings, in Paradox RE order
    bool ok() const;                 // no errors (warnings are fine)
    size_t errorCount() const;
    size_t warningCount() const;
};

// Reads (UTF-8, BOM allowed), parses, validates and loads the sigs.ini named by "signatures".
// A file that cannot be read or is not valid JSON gives one error with where = "" and the JSON
// line/column in the message.
LoadResult loadCheatFile(const std::filesystem::path& path);
// Same for text in memory; 'baseDir' resolves "signatures".
LoadResult loadCheatFileText(std::string_view text, const std::filesystem::path& baseDir);

// The rules the JSON Schema expresses (types, required/allowed keys, patterns, combinations).
std::vector<Problem> validateStructure(const json::Value& doc);
// Every rule of the spec (validateStructure + references, ranges, address syntax, cycles,
// hotkeys, signatures). 'sigs' may be null (signature names are then not checked); 'sigsError'
// (non-empty) is reported as an error at "signatures".
std::vector<Problem> validate(const json::Value& doc, const SigsFile* sigs, const std::string& sigsError = {});

// The "cave" text of a patch: hex bytes, site+N / site-N (a rel32 to the patch site plus N), slot
// (a rel32 to the cave's data slot) and @N (the byte at site + N), separated by spaces. False (and
// 'err') when malformed.
bool parseCaveText(std::string_view text, std::vector<CaveToken>& out, std::string* err = nullptr);
// The "original" of a patch: hex bytes and ?? (any byte) -> bytes (0 for ??) and which are ??.
bool parseOriginalBytes(std::string_view text, std::vector<uint8_t>& out, std::vector<bool>& any);
// Whether 'have' is what the patch's "original" spells.
bool originalMatches(const Cheat& c, const std::vector<uint8_t>& have);
// Hex byte text of patches ("90 90", "9090") -> bytes; false when malformed.
bool parseHexBytes(std::string_view text, std::vector<uint8_t>& out);
// Whether a JSON number fits a value type (nullopt) or why not ("is out of range for i32 (...)").
std::optional<std::string> numberFits(ValueType t, const json::Value& v);
// A JSON number as a Scalar (integers stay exact).
Scalar jsonToScalar(const json::Value& v);

}  // namespace paradox
