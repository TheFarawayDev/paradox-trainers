#include "core/model.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace paradox::app {
namespace {

double num(const json::Value& v, double fallback)
{
    return v.isNumber() ? v.asDouble() : fallback;
}

// Inserts thousands separators into a run of digits.
std::string groupDigits(const std::string& digits)
{
    std::string out;
    out.reserve(digits.size() + digits.size() / 3);
    for (size_t i = 0; i < digits.size(); ++i) {
        out.push_back(digits[i]);
        const size_t left = digits.size() - i - 1;
        if (left > 0 && left % 3 == 0) out.push_back(',');
    }
    return out;
}

std::string cleanNumberText(std::string_view text)
{
    std::string s;
    for (char c : text) {
        if (c == ',' || c == '_' || c == ' ' || c == '\t') continue;
        s.push_back(c);
    }
    return s;
}

}  // namespace

MenuModel MenuModel::build(const CheatFile& file)
{
    MenuModel m;
    for (const Category& cat : file.categories) {
        CardModel card;
        card.id = cat.id;
        card.name = cat.name;
        for (size_t i = 0; i < file.cheats.size(); ++i) {
            const Cheat& c = file.cheats[i];
            if (c.category != cat.id || !c.partOf.empty()) continue;   // a part goes on and off with its lead
            RowModel r;
            r.cheatIndex = i;
            r.id = c.id;
            r.name = c.name;
            r.description = c.description;
            r.warning = c.warning;
            r.control = c.control;
            r.action = c.action;
            r.fileHotkey = c.hotkey;
            r.plugin = c.action == Action::Plugin;
            for (const std::string& req : c.requiredCheats) {
                const Cheat* other = file.findCheat(req);
                r.requiredNames.push_back(other ? other->name : req);
            }
            if (c.action != Action::Patch && c.action != Action::Plugin && !c.value.empty()) {
                r.valueName = c.value;
                if (const ValueDef* v = file.findValue(c.value)) r.valueType = v->type;
            }
            if (c.control == Control::Number || c.control == Control::Slider) {
                r.min = num(c.min, 0.0);
                r.max = num(c.max, r.min);
                r.step = num(c.step, 1.0);
                r.factor = c.action == Action::Multiply;
                r.integer = !r.factor && r.valueType && !isFloatType(*r.valueType);
                r.decimals = r.integer ? 0 : std::max({decimalsForStep(r.step), decimalsForStep(r.min), decimalsForStep(r.max)});
                if (r.factor) r.decimals = std::max(r.decimals, 1);
                r.defaultControl = r.factor ? std::clamp(1.0, r.min, r.max) : r.min;
            }
            if (c.control == Control::Select) {
                for (const SelectOption& o : c.options) {
                    r.optionNames.push_back(o.name);
                    r.optionValues.push_back(num(o.value, 0.0));
                }
            }
            card.rows.push_back(std::move(r));
        }
        if (card.rows.empty()) continue;
        m.cheatCount += card.rows.size();
        m.cards.push_back(std::move(card));
    }
    // One warning on every cheat ("single player only") is said once for the trainer.
    if (m.cheatCount >= 2) {
        const std::string& first = m.cards.front().rows.front().warning;
        bool same = !first.empty();
        for (const CardModel& c : m.cards)
            for (const RowModel& r : c.rows) same = same && r.warning == first;
        if (same) m.commonWarning = first;
    }
    return m;
}

const RowModel* MenuModel::findRow(std::string_view cheatId) const
{
    for (const CardModel& c : cards)
        for (const RowModel& r : c.rows)
            if (r.id == cheatId) return &r;
    return nullptr;
}

CardModel MenuModel::pinnedCard(const std::vector<std::string>& cheatIds) const
{
    CardModel card;
    card.id = kPinnedCardId;
    card.name = "Pinned";
    for (const std::string& id : cheatIds) {
        const RowModel* row = findRow(id);
        if (!row) continue;
        if (std::any_of(card.rows.begin(), card.rows.end(), [&](const RowModel& r) { return r.id == id; })) continue;
        card.rows.push_back(*row);
    }
    return card;
}

int decimalsForStep(double step)
{
    if (!std::isfinite(step)) return 0;
    step = std::fabs(step);
    for (int d = 0; d <= 6; ++d) {
        const double scaled = step * std::pow(10.0, d);
        if (std::fabs(scaled - std::round(scaled)) < 1e-9 * std::max(1.0, scaled)) return d;
    }
    return 6;
}

std::string formatNumber(double v, int decimals)
{
    if (std::isnan(v)) return "nan";
    if (std::isinf(v)) return v < 0 ? "-inf" : "inf";
    decimals = std::clamp(decimals, 0, 9);
    char buf[400];
    std::snprintf(buf, sizeof(buf), "%.*f", decimals, std::fabs(v));
    const bool neg = v < 0 && std::strtod(buf, nullptr) != 0.0;
    const char* dot = std::strchr(buf, '.');
    const size_t intLen = dot ? static_cast<size_t>(dot - buf) : std::strlen(buf);
    std::string out = neg ? "-" : "";
    out += groupDigits(std::string(buf, intLen));
    if (dot) out += dot;
    return out;
}

std::string formatUnsigned(uint64_t v) { return groupDigits(std::to_string(v)); }

std::string formatInteger(int64_t v)
{
    if (v < 0) {
        const uint64_t mag = static_cast<uint64_t>(-(v + 1)) + 1u;   // no overflow for INT64_MIN
        return "-" + formatUnsigned(mag);
    }
    return formatUnsigned(static_cast<uint64_t>(v));
}

std::string formatLiveValue(ValueType t, const Scalar& v, int maxDecimals)
{
    switch (v.kind) {
    case Scalar::Kind::Int: return formatInteger(v.i);
    case Scalar::Kind::UInt: return t == ValueType::Bool ? (v.u ? "1" : "0") : formatUnsigned(v.u);
    case Scalar::Kind::Float: break;
    }
    if (!std::isfinite(v.f)) return formatNumber(v.f, 0);
    // f32 carries about 7 significant digits: do not show noise past them.
    int decimals = std::clamp(maxDecimals, 0, 9);
    if (t == ValueType::F32) {
        const double mag = std::fabs(v.f);
        const int intDigits = mag >= 1.0 ? static_cast<int>(std::floor(std::log10(mag))) + 1 : 1;
        decimals = std::clamp(7 - intDigits, 0, decimals);
    }
    std::string s = formatNumber(v.f, decimals);
    if (s.find('.') != std::string::npos) {
        while (!s.empty() && s.back() == '0') s.pop_back();
        if (!s.empty() && s.back() == '.') s.pop_back();
    }
    if (s == "-0") s = "0";
    return s;
}

std::string formatControlValue(const RowModel& row, double v)
{
    std::string s = formatNumber(v, row.decimals);
    return row.factor ? "x" + s : s;
}

bool parseNumberText(std::string_view text, double& out)
{
    std::string s = cleanNumberText(text);
    if (s.empty()) return false;
    double mul = 1.0;
    switch (std::toupper(static_cast<unsigned char>(s.back()))) {
    case 'K': mul = 1e3; break;
    case 'M': mul = 1e6; break;
    case 'B': mul = 1e9; break;
    case 'T': mul = 1e12; break;
    default: break;
    }
    if (mul != 1.0) s.pop_back();
    if (s.empty() || s == "-" || s == "+") return false;
    for (char c : s)
        if (!(std::isdigit(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '+' || c == 'e' || c == 'E')) return false;
    char* end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    if (!end || *end != '\0' || !std::isfinite(v)) return false;
    out = v * mul;
    return std::isfinite(out);
}

bool parseIntegerText(std::string_view text, int64_t& out)
{
    const std::string s = cleanNumberText(text);
    if (s.empty()) return false;
    size_t i = (s[0] == '-' || s[0] == '+') ? 1 : 0;
    if (i >= s.size()) return false;
    for (size_t k = i; k < s.size(); ++k)
        if (!std::isdigit(static_cast<unsigned char>(s[k]))) return false;
    errno = 0;
    char* end = nullptr;
    const long long v = std::strtoll(s.c_str(), &end, 10);
    if (errno == ERANGE || !end || *end != '\0') return false;
    out = static_cast<int64_t>(v);
    return true;
}

const char* multiplayerLabel(Multiplayer m)
{
    switch (m) {
    case Multiplayer::Blocked: return "Single player";
    case Multiplayer::Local: return "Works in co-op";
    case Multiplayer::Plugin: return "Synced";
    }
    return "Single player";
}

}  // namespace paradox::app
