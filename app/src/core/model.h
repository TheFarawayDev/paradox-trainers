// Paradox app: the trainer menu model, built from a cheat file without any UI code, and the
// number formatting and parsing the menu uses. Covered by app/tests (no window needed).
//
//   MenuModel m = MenuModel::build(engine.file());
//   for (const CardModel& card : m.cards) for (const RowModel& row : card.rows) ...
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "paradox/cheatfile.h"
#include "paradox/types.h"

namespace paradox::app {

struct RowModel {
    size_t cheatIndex = 0;               // index into CheatFile::cheats (and EngineStatus::cheats)
    std::string id, name, description, warning;
    Control control = Control::Toggle;
    Action action = Action::Set;
    std::string valueName;               // value the row drives ("" for patch and plugin)
    std::optional<ValueType> valueType;  // type of valueName
    std::string fileHotkey;              // hotkey as written in the file
    std::vector<std::string> requiredNames;   // names of the cheats this one requires
    // number / slider
    double min = 0, max = 0, step = 0;
    int decimals = 0;                    // decimals of the control value (from step, min and max)
    bool integer = false;                // the control takes whole numbers only
    bool factor = false;                 // slider multiply: the control value is a factor ("x1.5")
    double defaultControl = 0;           // initial control value (multiply: 1 within the range; else min)
    // select
    std::vector<std::string> optionNames;
    std::vector<double> optionValues;
    bool plugin = false;                 // action "plugin"
};

struct CardModel {
    std::string id, name;
    std::vector<RowModel> rows;
};

struct MenuModel {
    std::vector<CardModel> cards;        // categories that have cheats, in file order
    std::string commonWarning;           // the warning every cheat carries, when all carry the same one (shown once)
    size_t cheatCount = 0;
    static MenuModel build(const CheatFile& file);
    const RowModel* findRow(std::string_view cheatId) const;
    // The "Pinned" card: the rows of these cheats again, in the order given. It is a view the app
    // adds above the categories, not a category of the cheat file. Ids the file does not have (a
    // cheat a trainer update removed) and doubles are left out; no rows means there is no card.
    CardModel pinnedCard(const std::vector<std::string>& cheatIds) const;
};
// The pinned card's id. A category id never starts with '#', so it cannot clash with one.
inline constexpr const char* kPinnedCardId = "#pinned";

// Decimals needed to show multiples of 'step' exactly (0.5 -> 1, 0.25 -> 2, 1000 -> 0), max 6.
int decimalsForStep(double step);
// "1,234,567" / "-12.50": fixed decimals, thousands separators, never "-0".
std::string formatNumber(double v, int decimals);
// Integers with thousands separators (exact for 64-bit values).
std::string formatInteger(int64_t v);
std::string formatUnsigned(uint64_t v);
// A live value for display: integers grouped ("1,234,567"), floats with up to 'maxDecimals'
// decimals and trailing zeros removed ("12.5", "1,000,000.25"), bool "1"/"0".
std::string formatLiveValue(ValueType t, const Scalar& v, int maxDecimals = 3);
// The control value text ("5,000", "x1.5" for factors).
std::string formatControlValue(const RowModel& row, double v);
// Parses typed numbers: "12,000", "1.5K", "2M", "3B", "1T", "-50"; spaces and '_' are ignored.
// False when it is not a number.
bool parseNumberText(std::string_view text, double& out);
// Exact integer text ("123456789012", "-5", "12,000"); false for fractions, suffixes or overflow
// of int64.
bool parseIntegerText(std::string_view text, int64_t& out);

// Multiplayer policy as shown to users: "Single player", "Local only", "Synced".
const char* multiplayerLabel(Multiplayer m);

}  // namespace paradox::app
