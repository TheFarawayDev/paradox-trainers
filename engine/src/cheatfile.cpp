// Cheat file loader and validator: see paradox/cheatfile.h. The checks are a line-by-line port of
// validate_structure / validate / _semantic_cheat in tools/paradox-re/paradox_re/cheatfile.py.
#include "paradox/cheatfile.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <fstream>
#include <iterator>
#include <map>
#include <set>

#include "paradox/hotkeys.h"
#include "util.h"

namespace paradox {

using detail::format;
using detail::pyRepr;
using json::Value;

namespace {

// ------------------------------------------------------------------ tables (cheatfile.py)
const std::vector<std::string> kTypes = {"i8", "u8", "i16", "u16", "i32", "u32", "i64", "u64", "f32", "f64", "bool"};
const std::vector<std::string> kControls = {"toggle", "number", "slider", "button", "select"};
const std::vector<std::string> kActions = {"freeze", "set", "bits", "patch", "multiply", "add", "plugin"};
const std::vector<std::string> kMultiplayer = {"blocked", "local", "plugin"};
const std::vector<std::string> kTopKeys = {"format", "game", "trainer", "signatures", "values", "categories", "cheats"};
const std::vector<std::string> kGameRequired = {"id", "name", "process"};
const std::vector<std::string> kGameOptional = {"module", "steam_appid", "epic_id", "gog_id", "builds"};
const std::vector<std::string> kTrainerRequired = {"version", "author"};
const std::vector<std::string> kTrainerOptional = {"updated", "multiplayer", "plugin"};
const std::vector<std::string> kBuildRequired = {"pe_timestamp", "size_of_image"};
const std::vector<std::string> kBuildOptional = {"label"};
const std::vector<std::string> kCheatBase = {"id", "name", "category", "control", "action"};
const std::vector<std::string> kCheatOptional = {"description", "hotkey", "part_of", "requires", "warning"};
const std::vector<std::string> kCheatExtras = {"value", "to", "on", "off", "mask", "site", "bytes", "original", "min",
                                               "max", "step", "amount", "options", "plugin_command", "args", "cave"};
const std::vector<std::string> kNumberKeys = {"to", "on", "off", "min", "max", "step", "amount"};

const std::vector<StandardCategory> kStandardCategories = {
    {"player", "Player"},           {"money", "Money and resources"}, {"items", "Items and equipment"},
    {"units", "Units and vehicles"}, {"world", "World"},               {"game", "Game"}};

std::string standardCategoryIds()
{
    std::string out;
    for (const StandardCategory& c : kStandardCategories) out += (out.empty() ? "" : ", ") + std::string(c.id);
    return out;
}

struct Combo {
    std::vector<std::string> required, optional;
};

const Combo* comboFor(const std::string& ctl, const std::string& act)
{
    static const std::map<std::pair<std::string, std::string>, Combo> combos = [] {
        std::map<std::pair<std::string, std::string>, Combo> m;
        m[{"toggle", "freeze"}] = {{"value"}, {"to"}};
        m[{"toggle", "set"}] = {{"value", "on", "off"}, {}};
        m[{"toggle", "bits"}] = {{"value", "mask"}, {}};
        // "bytes" for a plain patch, or "cave" (and optionally "value") for a patch with a code cave
        m[{"toggle", "patch"}] = {{"site", "original"}, {"bytes", "cave", "value"}};
        m[{"number", "set"}] = {{"value", "min", "max", "step"}, {}};
        m[{"slider", "set"}] = {{"value", "min", "max", "step"}, {}};
        m[{"slider", "multiply"}] = {{"value", "min", "max", "step"}, {}};
        m[{"button", "add"}] = {{"value", "amount"}, {}};
        m[{"button", "set"}] = {{"value", "to"}, {}};
        m[{"select", "set"}] = {{"value", "options"}, {}};
        for (const std::string& c : kControls) m[{c, "plugin"}] = {{"plugin_command"}, {"args"}};
        return m;
    }();
    auto it = combos.find({ctl, act});
    return it == combos.end() ? nullptr : &it->second;
}

bool contains(const std::vector<std::string>& v, std::string_view s) { return std::find(v.begin(), v.end(), s) != v.end(); }

std::string join(const std::vector<std::string>& v, const char* sep)
{
    std::string out;
    for (size_t i = 0; i < v.size(); ++i) {
        if (i) out += sep;
        out += v[i];
    }
    return out;
}

// ------------------------------------------------------------------ patterns (RE_* of cheatfile.py)
bool isLower(char c) { return c >= 'a' && c <= 'z'; }
bool isUpper(char c) { return c >= 'A' && c <= 'Z'; }
bool isDigit(char c) { return c >= '0' && c <= '9'; }
bool isHexC(char c) { return isDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

bool reGameId(std::string_view s)   // ^[a-z0-9][a-z0-9-]*$
{
    if (s.empty() || !(isLower(s[0]) || isDigit(s[0]))) return false;
    for (char c : s)
        if (!(isLower(c) || isDigit(c) || c == '-')) return false;
    return true;
}
bool reId(std::string_view s)   // ^[a-z][a-z0-9_]*$
{
    if (s.empty() || !isLower(s[0])) return false;
    for (char c : s)
        if (!(isLower(c) || isDigit(c) || c == '_')) return false;
    return true;
}
bool reName(std::string_view s)   // ^[A-Za-z_][A-Za-z0-9_]*$
{
    if (s.empty() || !(isLower(s[0]) || isUpper(s[0]) || s[0] == '_')) return false;
    for (char c : s)
        if (!(isLower(c) || isUpper(c) || isDigit(c) || c == '_')) return false;
    return true;
}
bool reText(std::string_view s)   // ^[ -~]*$
{
    for (char c : s)
        if (c < ' ' || c > '~') return false;
    return true;
}
bool reFile(std::string_view s, bool allowDll)   // ^[^\\/:*?"<>|]+\.(exe|dll)$ (case-insensitive ext)
{
    if (s.size() < 5) return false;
    const std::string_view ext = s.substr(s.size() - 4);
    if (!detail::iequals(ext, ".exe") && !(allowDll && detail::iequals(ext, ".dll"))) return false;
    for (char c : s.substr(0, s.size() - 4))
        if (std::string_view("\\/:*?\"<>|").find(c) != std::string_view::npos) return false;
    return true;
}
bool reHex32(std::string_view s)   // ^0x[0-9A-Fa-f]{1,8}$
{
    if (s.size() < 3 || s.size() > 10 || s[0] != '0' || s[1] != 'x') return false;
    for (char c : s.substr(2))
        if (!isHexC(c)) return false;
    return true;
}
bool reVersion(std::string_view s)   // ^[0-9]+\.[0-9]+\.[0-9]+$
{
    int parts = 0;
    size_t i = 0;
    while (true) {
        size_t j = i;
        while (j < s.size() && isDigit(s[j])) ++j;
        if (j == i) return false;
        ++parts;
        if (j == s.size()) return parts == 3;
        if (s[j] != '.' || parts == 3) return false;
        i = j + 1;
    }
}
bool reDate(std::string_view s)   // ^[0-9]{4}-[0-9]{2}-[0-9]{2}$
{
    if (s.size() != 10) return false;
    for (size_t i = 0; i < 10; ++i) {
        if (i == 4 || i == 7) { if (s[i] != '-') return false; }
        else if (!isDigit(s[i])) return false;
    }
    return true;
}
bool rePlugin(std::string_view s)   // ^[A-Za-z0-9_-]+$
{
    if (s.empty()) return false;
    for (char c : s)
        if (!(isLower(c) || isUpper(c) || isDigit(c) || c == '_' || c == '-')) return false;
    return true;
}
bool reOriginal(std::string_view s)   // ^(?:[0-9A-Fa-f]{2}|\?\?)( ?(?:[0-9A-Fa-f]{2}|\?\?))*$
{
    size_t i = 0;
    bool first = true;
    while (i < s.size()) {
        if (!first && s[i] == ' ') ++i;
        if (i + 2 > s.size()) return false;
        const bool any = s[i] == '?' && s[i + 1] == '?';
        if (!any && (!isHexC(s[i]) || !isHexC(s[i + 1]))) return false;
        i += 2;
        first = false;
    }
    return !first;
}
bool reBytes(std::string_view s)   // ^[0-9A-Fa-f]{2}( ?[0-9A-Fa-f]{2})*$
{
    size_t i = 0;
    bool first = true;
    while (i < s.size()) {
        if (!first && s[i] == ' ') ++i;
        if (i + 2 > s.size() || !isHexC(s[i]) || !isHexC(s[i + 1])) return false;
        i += 2;
        first = false;
    }
    return !first;
}

// ------------------------------------------------------------------ exact number comparisons
// JSON numbers compare like Python ints and floats: exactly.
struct NumX {
    bool isInt = true;
    bool neg = false;
    uint64_t mag = 0;
    double d = 0;
};

NumX numOf(const Value& v)
{
    NumX n;
    switch (v.numKind()) {
    case json::NumKind::Int: {
        const int64_t i = v.asInt64();
        n.neg = i < 0;
        n.mag = i < 0 ? static_cast<uint64_t>(0) - static_cast<uint64_t>(i) : static_cast<uint64_t>(i);
        break;
    }
    case json::NumKind::UInt: n.mag = v.asUInt64(); break;
    default: n.isInt = false; n.d = v.asDouble(); break;
    }
    return n;
}
NumX intX(int64_t i)
{
    NumX n;
    n.neg = i < 0;
    n.mag = i < 0 ? static_cast<uint64_t>(0) - static_cast<uint64_t>(i) : static_cast<uint64_t>(i);
    return n;
}
NumX uintX(uint64_t u) { NumX n; n.mag = u; return n; }
NumX dblX(double d) { NumX n; n.isInt = false; n.d = d; return n; }

constexpr int kUnordered = 2;

int cmpIntDouble(const NumX& a, double d)   // a is an integer
{
    if (std::isnan(d)) return kUnordered;
    const int sa = a.mag == 0 ? 0 : (a.neg ? -1 : 1);
    const int sd = d == 0 ? 0 : (d < 0 ? -1 : 1);
    if (sa != sd) return sa < sd ? -1 : 1;
    if (sa == 0) return 0;
    const double dm = std::fabs(d);
    int m;   // magnitude comparison: |a| vs |d|
    if (dm >= 18446744073709551616.0) m = -1;
    else {
        const double fl = std::floor(dm);
        const uint64_t f = static_cast<uint64_t>(fl);
        if (a.mag < f) m = -1;
        else if (a.mag > f) m = 1;
        else m = (dm - fl) > 0 ? -1 : 0;
    }
    return sa > 0 ? m : -m;
}

int cmpX(const NumX& a, const NumX& b)
{
    if (a.isInt && b.isInt) {
        const int sa = a.mag == 0 ? 0 : (a.neg ? -1 : 1);
        const int sb = b.mag == 0 ? 0 : (b.neg ? -1 : 1);
        if (sa != sb) return sa < sb ? -1 : 1;
        const int m = a.mag < b.mag ? -1 : (a.mag > b.mag ? 1 : 0);
        return sa >= 0 ? m : -m;
    }
    if (!a.isInt && !b.isInt) {
        if (std::isnan(a.d) || std::isnan(b.d)) return kUnordered;
        return a.d < b.d ? -1 : (a.d > b.d ? 1 : 0);
    }
    if (a.isInt) return cmpIntDouble(a, b.d);
    const int r = cmpIntDouble(b, a.d);
    return r == kUnordered ? r : -r;
}
bool gt(const NumX& a, const NumX& b) { return cmpX(a, b) == 1; }
bool lt(const NumX& a, const NumX& b) { return cmpX(a, b) == -1; }
bool eq(const NumX& a, const NumX& b) { return cmpX(a, b) == 0; }
NumX absX(NumX a)
{
    if (a.isInt) a.neg = false;
    else a.d = std::fabs(a.d);
    return a;
}

bool isNum(const Value* v) { return v && v->isNumber(); }
bool isInt(const Value* v) { return v && v->isIntegral(); }

struct Limits {
    bool integral;
    NumX lo, hi;
    std::string loText, hiText;
    NumX span;   // hi - lo
};

Limits typeLimits(const std::string& t)
{
    Limits l;
    if (t == "bool") {
        l.integral = true;
        l.lo = intX(0);
        l.hi = intX(1);
        l.span = intX(1);
    } else if (t == "f32" || t == "f64") {
        const double mx = t == "f32" ? 3.4028234663852886e38 : DBL_MAX;
        l.integral = false;
        l.lo = dblX(-mx);
        l.hi = dblX(mx);
        l.span = dblX(mx * 2);   // inf for f64, as in Python
        l.loText = format("%g", -mx);
        l.hiText = format("%g", mx);
        return l;
    } else {
        const int bits = std::stoi(t.substr(1));
        l.integral = true;
        if (t[0] == 'i') {
            const uint64_t half = 1ull << (bits - 1);
            NumX lo;
            lo.neg = true;
            lo.mag = half;
            l.lo = lo;
            l.hi = uintX(half - 1);
        } else {
            l.lo = intX(0);
            l.hi = uintX(bits == 64 ? UINT64_MAX : (1ull << bits) - 1);
        }
        l.span = uintX(bits == 64 ? UINT64_MAX : (1ull << bits) - 1);
    }
    auto text = [](const NumX& n) { return (n.neg && n.mag ? "-" : "") + std::to_string(n.mag); };
    l.loText = text(l.lo);
    l.hiText = text(l.hi);
    return l;
}

std::optional<std::string> fits(const std::string& t, const Value& v)
{
    const Limits l = typeLimits(t);
    if (!v.isNumber() || !v.isFinite()) return std::string("is not a finite number");
    if (l.integral && !v.isIntegral()) return format("has a fraction, but %s is an integer type", t.c_str());
    const NumX x = numOf(v);
    if (lt(x, l.lo) || gt(x, l.hi))
        return format("is out of range for %s (%s..%s)", t.c_str(), l.loText.c_str(), l.hiText.c_str());
    return std::nullopt;
}

std::string numText(const Value& v) { return v.numberDisplay(); }

// A JSON value for messages where Python prints str(value) of a non-string.
std::string plain(const Value* v)
{
    if (!v) return "None";
    if (v->isString()) return v->asString();
    if (v->isNull()) return "None";
    if (v->isBool()) return v->asBool() ? "True" : "False";
    if (v->isNumber()) return v->numberDisplay();
    return v->dump();
}

std::string reprOf(const Value* v)
{
    if (v && v->isString()) return pyRepr(v->asString());
    return plain(v);
}

const std::string* str(const Value* v) { return v && v->isString() ? &v->asString() : nullptr; }

// ------------------------------------------------------------------ checker
struct Checker {
    std::vector<Problem> problems;

    void err(const std::string& where, const std::string& msg) { problems.push_back({Problem::Level::Error, where, msg}); }
    void warn(const std::string& where, const std::string& msg) { problems.push_back({Problem::Level::Warning, where, msg}); }

    void keys(const Value& obj, const std::string& where, const std::vector<std::string>& required,
              const std::vector<std::string>& optional)
    {
        for (const std::string& k : required)
            if (!obj.has(k)) err(where, "missing key \"" + k + "\"");
        for (const auto& [k, v] : obj.members()) {
            if (contains(required, k) || contains(optional, k) || detail::startsWith(k, "x_")) continue;
            err(where, "unknown key \"" + k + "\" (keys of your own must start with x_)");
        }
    }

    template <class Pred>
    void string(const Value& obj, const std::string& key, const std::string& where, Pred pattern, const char* what,
                bool nonempty = true)
    {
        const Value* v = obj.find(key);
        if (!v) return;
        if (!v->isString()) err(where, "\"" + key + "\" must be a string");
        else if (nonempty && v->asString().empty()) err(where, "\"" + key + "\" must not be empty");
        else if (!pattern(v->asString()))
            err(where, "\"" + key + "\" " + pyRepr(v->asString()) + " is not " + (what && *what ? what : "valid"));
    }

    void text(const Value& obj, const std::string& key, const std::string& where)
    {
        string(obj, key, where, reText, "plain printable ASCII text");
    }
};

bool anyStr(std::string_view) { return true; }

std::string whereCheat(const Value& c, size_t i)
{
    if (c.isObject()) {
        const std::string* id = str(c.find("id"));
        if (id && !id->empty()) return "cheat " + *id;
    }
    return format("cheats[%zu]", i);
}

void structureCheat(Checker& ck, const Value& c, const std::string& w)
{
    if (!c.isObject()) {
        ck.err(w, "must be an object");
        return;
    }
    const Value* ctlV = c.find("control");
    const Value* actV = c.find("action");
    const std::string* ctl = str(ctlV);
    const std::string* act = str(actV);
    const bool ctlOk = ctl && contains(kControls, *ctl);
    const bool actOk = act && contains(kActions, *act);
    if (ctlV && !ctlOk) ck.err(w, "\"control\" must be one of " + join(kControls, ", "));
    if (actV && !actOk) ck.err(w, "\"action\" must be one of " + join(kActions, ", "));
    const Combo* combo = (ctl && act) ? comboFor(*ctl, *act) : nullptr;
    if (!combo && ctlOk && actOk) {
        std::vector<std::string> ok;
        for (const std::string& a : kActions)
            if (comboFor(*ctl, a)) ok.push_back(a);
        std::sort(ok.begin(), ok.end());
        ck.err(w, "control " + *ctl + " cannot use action " + *act + " (possible: " + join(ok, ", ") + ")");
    }
    std::vector<std::string> req = kCheatBase, opt;
    if (combo) {
        req.insert(req.end(), combo->required.begin(), combo->required.end());
        opt = combo->optional;
    } else {
        opt = kCheatExtras;
    }
    opt.insert(opt.end(), kCheatOptional.begin(), kCheatOptional.end());
    ck.keys(c, w, req, opt);
    ck.string(c, "id", w, reId, "an id (lowercase letters, digits and _, starting with a letter)");
    ck.text(c, "name", w);
    ck.string(c, "category", w, reId, "a category id");
    ck.text(c, "description", w);
    ck.text(c, "warning", w);
    ck.string(c, "hotkey", w, [](std::string_view s) { return isHotkeyText(s); }, "a hotkey like F1, Ctrl+F2 or Shift+Num5");
    ck.string(c, "part_of", w, reId, "a cheat id");
    ck.string(c, "value", w, reName, "a value name");
    ck.string(c, "site", w, reName, "a signature name");
    ck.string(c, "bytes", w, reBytes, "hex bytes like \"90 90\"");
    ck.string(c, "original", w, reOriginal, "hex bytes like \"74 05\" (?? for any byte, with \"cave\")");
    ck.string(c, "cave", w, [](std::string_view s) { std::vector<CaveToken> t; return parseCaveText(s, t); },
              "code cave text: hex bytes, site+N, site-N and slot");
    ck.string(c, "plugin_command", w, reName, "a command name");
    for (const std::string& k : kNumberKeys)
        if (c.has(k) && !isNum(c.find(k))) ck.err(w, "\"" + k + "\" must be a number");
    const Value* step = c.find("step");
    if (isNum(step) && !gt(numOf(*step), intX(0))) ck.err(w, "\"step\" must be greater than 0");
    const Value* mask = c.find("mask");
    if (mask && !(isInt(mask) && !lt(numOf(*mask), intX(1)) && cmpX(numOf(*mask), intX(1)) != kUnordered))
        ck.err(w, "\"mask\" must be a positive integer");
    if (const Value* r = c.find("requires")) {
        bool good = r->isArray();
        if (good)
            for (const Value& x : r->items())
                if (!x.isString() || !reId(x.asString())) good = false;
        if (!good) ck.err(w, "\"requires\" must be a list of cheat ids");
        else {
            std::set<std::string> seen;
            for (const Value& x : r->items()) seen.insert(x.asString());
            if (seen.size() != r->items().size()) ck.err(w, "\"requires\" lists a cheat twice");
        }
    }
    if (const Value* o = c.find("options")) {
        if (!o->isArray() || o->items().empty()) ck.err(w, "\"options\" must be a non-empty list");
        else {
            for (size_t k = 0; k < o->items().size(); ++k) {
                const Value& item = o->items()[k];
                const std::string ow = format("%s option %zu", w.c_str(), k + 1);
                if (!item.isObject()) {
                    ck.err(ow, "must be an object");
                    continue;
                }
                ck.keys(item, ow, {"name", "value"}, {});
                ck.text(item, "name", ow);
                if (item.has("value") && !isNum(item.find("value"))) ck.err(ow, "\"value\" must be a number");
            }
        }
    }
}

// value_order(): dependency order and the reference cycles (each as a path a -> b -> a).
std::vector<std::vector<std::string>> findCycles(const std::vector<std::pair<std::string, std::vector<std::string>>>& deps)
{
    std::map<std::string, const std::vector<std::string>*> index;
    for (const auto& [n, d] : deps) index[n] = &d;
    std::map<std::string, int> state;
    std::vector<std::vector<std::string>> cycles;
    std::function<void(const std::string&, std::vector<std::string>)> visit = [&](const std::string& n,
                                                                                  std::vector<std::string> stack) {
        const int st = state.count(n) ? state[n] : 0;
        if (st == 2) return;
        if (st == 1) {
            auto it = std::find(stack.begin(), stack.end(), n);
            std::vector<std::string> cyc(it, stack.end());
            cyc.push_back(n);
            std::vector<std::string> key(cyc.begin(), cyc.end() - 1);
            std::sort(key.begin(), key.end());
            bool dup = false;
            for (const auto& c : cycles) {
                std::vector<std::string> k2(c.begin(), c.end() - 1);
                std::sort(k2.begin(), k2.end());
                if (k2 == key) dup = true;
            }
            if (!dup) cycles.push_back(cyc);
            return;
        }
        state[n] = 1;
        auto self = index.find(n);
        if (self != index.end()) {
            std::vector<std::string> next = stack;
            next.push_back(n);
            for (const std::string& d : *self->second)
                if (index.count(d)) visit(d, next);
        }
        state[n] = 2;
    };
    for (const auto& [n, d] : deps) visit(n, {});
    return cycles;
}

void semanticCheat(Checker& ck, const Value& c, const std::string& w, const Value& vals, const Value& trainer,
                   const std::map<std::string, std::string>* sigNames, const SigsFile* sigs)
{
    const std::string* act = str(c.find("action"));
    const std::string* ctl = str(c.find("control"));
    const std::string a = act ? *act : "";
    const std::string ctrl = ctl ? *ctl : "";
    auto truthy = [](const Value* v) {
        if (!v || v->isNull()) return false;
        if (v->isBool()) return v->asBool();
        if (v->isString()) return !v->asString().empty();
        if (v->isNumber()) return v->asDouble() != 0;
        return v->size() > 0;
    };
    if (a == "plugin") {
        if (!truthy(trainer.find("plugin"))) ck.err(w, "action \"plugin\" needs trainer.plugin (the plugin DLL name)");
        return;
    }
    if (a == "patch") {
        const std::string* site = str(c.find("site"));
        if (site && sigNames) {
            auto it = sigNames->find(detail::lower(*site));
            if (it == sigNames->end()) ck.err(w, "site " + *site + " is not in the sigs.ini file");
            else {
                const SigEntry* e = sigs->find(it->second);
                if (e && (e->isValue || e->isCapture))
                    ck.err(w, "site " + *site + " is a kind = " + e->kindName() + " signature; a patch site needs kind = address");
            }
        }
        const std::string* b = str(c.find("bytes"));
        const std::string* o = str(c.find("original"));
        const std::string* cv = str(c.find("cave"));
        if (c.has("bytes") == c.has("cave")) ck.err(w, "a patch needs one of \"bytes\" and \"cave\"");
        if (c.has("value") && !c.has("cave")) ck.err(w, "\"value\" on a patch needs \"cave\" (it fills the cave's slot)");
        if (o && reOriginal(*o) && !reBytes(*o) && !c.has("cave")) ck.err(w, "?? in \"original\" needs \"cave\"");
        if (cv && o && reOriginal(*o)) {
            std::vector<uint8_t> ob;
            std::vector<bool> any;
            parseOriginalBytes(*o, ob, any);
            if (ob.size() < static_cast<size_t>(kCaveMinSteal) || ob.size() > static_cast<size_t>(kCaveMaxSteal))
                ck.err(w, format("a patch with a cave replaces %d to %d bytes (\"original\")", kCaveMinSteal, kCaveMaxSteal));
            std::vector<CaveToken> t;
            if (parseCaveText(*cv, t) && t.size() > static_cast<size_t>(kCaveMaxCode)) ck.err(w, format("the cave is longer than %d bytes", kCaveMaxCode));
            for (const CaveToken& x : t)
                if (x.kind == CaveToken::Kind::SiteByte && static_cast<size_t>(x.n) >= ob.size()) {
                    ck.err(w, format("@%d is past the end of \"original\"", static_cast<int>(x.n)));
                    break;
                }
        }
        if (const std::string* vn = str(c.find("value")); vn && c.has("cave")) {
            const Value* v = vals.isObject() ? vals.find(*vn) : nullptr;
            const std::string* tp = v && v->isObject() ? str(v->find("type")) : nullptr;
            if (!v || !v->isObject()) ck.err(w, "value " + *vn + " does not exist (add it to \"values\")");
            else if (tp && *tp != "u64" && *tp != "i64" && *tp != "u32")
                ck.err(w, "the cave slot value " + *vn + " must be a u64 (a pointer), or a u32 in a 32-bit game");
        }
        if (b && o && reBytes(*b) && reBytes(*o)) {
            auto strip = [](std::string s) {
                s.erase(std::remove(s.begin(), s.end(), ' '), s.end());
                return s.size();
            };
            if (strip(*b) != strip(*o)) ck.err(w, "\"bytes\" and \"original\" must have the same length");
        }
        return;
    }
    const std::string* vname = str(c.find("value"));
    if (!vname) return;
    const Value* v = vals.isObject() ? vals.find(*vname) : nullptr;
    if (!v || !v->isObject()) {
        ck.err(w, "value " + *vname + " does not exist (add it to \"values\")");
        return;
    }
    const std::string* tp = str(v->find("type"));
    if (!tp || !contains(kTypes, *tp)) return;
    const std::string t = *tp;
    if (t == "bool" && (a == "bits" || a == "add" || a == "multiply")) {
        ck.err(w, "action " + a + " does not work on the bool value " + *vname);
        return;
    }
    if (t == "bool" && ctrl == "slider") {
        ck.err(w, "a slider does not work on the bool value " + *vname);
        return;
    }
    const Value* mn = c.find("min");
    const Value* mx = c.find("max");
    if (a == "bits") {
        const Value* mask = c.find("mask");
        if (t == "f32" || t == "f64") ck.err(w, "action bits needs an integer value; " + *vname + " is " + t);
        else if (isInt(mask) && gt(numOf(*mask), typeLimits("u" + t.substr(1)).hi)) {
            uint64_t m = mask->numKind() == json::NumKind::Double ? static_cast<uint64_t>(mask->asDouble())
                                                                   : mask->asUInt64();
            std::string hx = mask->numKind() == json::NumKind::BigInt ? mask->numberDisplay() : detail::hex(m);
            ck.err(w, "mask " + hx + " does not fit in " + t);
        }
        return;
    }
    if (a == "multiply") {
        if (isNum(mn) && isNum(mx) && gt(numOf(*mn), numOf(*mx)))
            ck.err(w, "min " + numText(*mn) + " is greater than max " + numText(*mx));
        return;
    }
    std::vector<std::string> checks;
    if (a == "freeze" && c.has("to")) checks.push_back("to");
    else if (a == "set" && ctrl == "toggle") checks = {"on", "off"};
    else if (a == "set" && (ctrl == "number" || ctrl == "slider")) {
        checks = {"min", "max"};
        if (isNum(mn) && isNum(mx) && gt(numOf(*mn), numOf(*mx)))
            ck.err(w, "min " + numText(*mn) + " is greater than max " + numText(*mx));
        const bool integral = typeLimits(t).integral;
        const Value* step = c.find("step");
        if (integral && isNum(step) && !isInt(step))
            ck.err(w, "step " + numText(*step) + " has a fraction, but " + t + " is an integer type");
    } else if (a == "set" && ctrl == "button") checks.push_back("to");
    else if (a == "set" && ctrl == "select") {
        const Value* opts = c.find("options");
        std::vector<const Value*> names;
        if (opts && opts->isArray()) {
            for (size_t k = 0; k < opts->items().size(); ++k) {
                const Value& o = opts->items()[k];
                if (!o.isObject()) continue;
                const Value* ov = o.find("value");
                if (isNum(ov)) {
                    if (auto why = fits(t, *ov))
                        ck.err(w, format("option %zu value %s %s", k + 1, numText(*ov).c_str(), why->c_str()));
                }
                const Value* on = o.find("name");
                for (const Value* prev : names) {
                    const bool same = (!prev && !on) || (prev && on && prev->dump() == on->dump());
                    if (same) {
                        ck.err(w, "option name " + reprOf(on) + " is used twice");
                        break;
                    }
                }
                names.push_back(on);
            }
        }
    } else if (a == "add") {
        const Value* amt = c.find("amount");
        const Limits l = typeLimits(t);
        if (isNum(amt)) {
            if (l.integral && !isInt(amt))
                ck.err(w, "amount " + numText(*amt) + " has a fraction, but " + t + " is an integer type");
            else if (gt(absX(numOf(*amt)), l.span))
                ck.err(w, "amount " + numText(*amt) + " is out of range for " + t);
            else if (eq(numOf(*amt), intX(0)))
                ck.warn(w, "amount 0 does nothing");
        }
    }
    for (const std::string& k : checks) {
        const Value* x = c.find(k);
        if (isNum(x))
            if (auto why = fits(t, *x)) ck.err(w, k + " " + numText(*x) + " " + *why);
    }
}

}  // namespace

// ------------------------------------------------------------------ public helpers
std::string Problem::str() const
{
    const char* lv = level == Level::Error ? "error" : "warning";
    return where.empty() ? std::string(lv) + ": " + message : std::string(lv) + ": " + where + ": " + message;
}

const std::vector<StandardCategory>& standardCategories() { return kStandardCategories; }

int standardCategoryIndex(std::string_view id)
{
    for (size_t i = 0; i < kStandardCategories.size(); ++i)
        if (id == kStandardCategories[i].id) return static_cast<int>(i);
    return -1;
}

const char* controlName(Control c)
{
    static const char* n[] = {"toggle", "number", "slider", "button", "select"};
    return n[static_cast<int>(c)];
}
const char* actionName(Action a)
{
    static const char* n[] = {"freeze", "set", "bits", "patch", "multiply", "add", "plugin"};
    return n[static_cast<int>(a)];
}
const char* multiplayerName(Multiplayer m)
{
    static const char* n[] = {"blocked", "local", "plugin"};
    return n[static_cast<int>(m)];
}

bool parseCaveText(std::string_view text, std::vector<CaveToken>& out, std::string* err)
{
    out.clear();
    auto fail = [&](const std::string& why) {
        if (err) *err = why;
        out.clear();
        return false;
    };
    size_t i = 0;
    while (i < text.size()) {
        if (text[i] == ' ') { ++i; continue; }
        size_t j = text.find(' ', i);
        if (j == std::string_view::npos) j = text.size();
        const std::string_view w = text.substr(i, j - i);
        i = j;
        CaveToken t;
        if (w.size() >= 2 && w.size() <= 3 && w[0] == '@' && isDigit(w[1]) && (w.size() == 2 || isDigit(w[2]))) {
            t.kind = CaveToken::Kind::SiteByte;
            t.n = w.size() == 2 ? w[1] - '0' : (w[1] - '0') * 10 + (w[2] - '0');
            out.push_back(t);
            continue;
        }
        if (w == "slot") {
            t.kind = CaveToken::Kind::Slot;
            for (int k = 0; k < 4; ++k) out.push_back(t);   // a rel32 is four bytes
            continue;
        }
        if (w.size() > 5 && w.substr(0, 4) == "site" && (w[4] == '+' || w[4] == '-')) {
            std::string_view num = w.substr(5);
            int base = 10;
            if (num.size() > 2 && num[0] == '0' && (num[1] == 'x' || num[1] == 'X')) { base = 16; num = num.substr(2); }
            if (num.empty() || num.size() > 8) return fail("bad offset in " + std::string(w));
            int64_t n = 0;
            for (char ch : num) {
                const int d = isDigit(ch) ? ch - '0' : (base == 16 && isHexC(ch)) ? (ch | 0x20) - 'a' + 10 : -1;
                if (d < 0) return fail("bad offset in " + std::string(w));
                n = n * base + d;
            }
            t.kind = CaveToken::Kind::Site;
            t.n = w[4] == '-' ? -n : n;
            for (int k = 0; k < 4; ++k) out.push_back(t);
            continue;
        }
        if (w.size() == 2 && isHexC(w[0]) && isHexC(w[1])) {
            auto hv = [](char c) { return isDigit(c) ? c - '0' : (c | 0x20) - 'a' + 10; };
            t.kind = CaveToken::Kind::Byte;
            t.n = hv(w[0]) * 16 + hv(w[1]);
            out.push_back(t);
            continue;
        }
        return fail("\"" + std::string(w) + "\" is not a hex byte, site+N, site-N, slot or @N");
    }
    if (out.empty()) return fail("the cave is empty");
    return true;
}

bool parseOriginalBytes(std::string_view text, std::vector<uint8_t>& out, std::vector<bool>& any)
{
    out.clear();
    any.clear();
    if (!reOriginal(text)) return false;
    auto hv = [](char c) { return isDigit(c) ? c - '0' : (c | 0x20) - 'a' + 10; };
    for (size_t i = 0; i < text.size();) {
        if (text[i] == ' ') { ++i; continue; }
        const bool a = text[i] == '?';
        out.push_back(a ? 0 : static_cast<uint8_t>(hv(text[i]) * 16 + hv(text[i + 1])));
        any.push_back(a);
        i += 2;
    }
    return true;
}

bool originalMatches(const Cheat& c, const std::vector<uint8_t>& have)
{
    if (have.size() != c.original.size()) return false;
    for (size_t i = 0; i < have.size(); ++i)
        if ((i >= c.originalAny.size() || !c.originalAny[i]) && have[i] != c.original[i]) return false;
    return true;
}

bool parseHexBytes(std::string_view text, std::vector<uint8_t>& out)
{
    out.clear();
    if (!reBytes(text)) return false;
    auto hv = [](char c) { return isDigit(c) ? c - '0' : (c | 0x20) - 'a' + 10; };
    for (size_t i = 0; i < text.size();) {
        if (text[i] == ' ') { ++i; continue; }
        out.push_back(static_cast<uint8_t>(hv(text[i]) * 16 + hv(text[i + 1])));
        i += 2;
    }
    return true;
}

std::optional<std::string> numberFits(ValueType t, const json::Value& v) { return fits(typeName(t), v); }

Scalar jsonToScalar(const json::Value& v)
{
    switch (v.numKind()) {
    case json::NumKind::Int: return Scalar::fromInt(v.asInt64());
    case json::NumKind::UInt: return Scalar::fromUInt(v.asUInt64());
    default: return Scalar::fromFloat(v.asDouble());
    }
}

const ValueDef* CheatFile::findValue(std::string_view name) const
{
    for (const ValueDef& v : values)
        if (v.name == name) return &v;
    return nullptr;
}
const Cheat* CheatFile::findCheat(std::string_view id) const
{
    for (const Cheat& c : cheats)
        if (c.id == id) return &c;
    return nullptr;
}
const Category* CheatFile::findCategory(std::string_view id) const
{
    for (const Category& c : categories)
        if (c.id == id) return &c;
    return nullptr;
}

bool LoadResult::ok() const { return errorCount() == 0; }
size_t LoadResult::errorCount() const
{
    return static_cast<size_t>(std::count_if(problems.begin(), problems.end(), [](const Problem& p) { return p.isError(); }));
}
size_t LoadResult::warningCount() const { return problems.size() - errorCount(); }

// ------------------------------------------------------------------ validation
std::vector<Problem> validateStructure(const Value& doc)
{
    Checker ck;
    if (!doc.isObject()) {
        ck.err("", "the file must contain a JSON object");
        return ck.problems;
    }
    ck.keys(doc, "top level", kTopKeys, {});
    if (const Value* f = doc.find("format")) {
        if (isInt(f) && gt(numOf(*f), intX(kCheatFileFormat)))
            ck.err("top level", format("format %s is newer than this engine knows (%d); update Paradox",
                                       f->numberDisplay().c_str(), kCheatFileFormat));
        else if (!(isInt(f) && eq(numOf(*f), intX(kCheatFileFormat))))
            ck.err("top level", format("\"format\" must be %d", kCheatFileFormat));
    }
    // game
    const Value* g = doc.find("game");
    if (g && !g->isObject()) ck.err("game", "must be an object");
    else if (g) {
        ck.keys(*g, "game", kGameRequired, kGameOptional);
        ck.string(*g, "id", "game", reGameId, "lowercase letters, digits and -");
        ck.text(*g, "name", "game");
        ck.string(*g, "process", "game", [](std::string_view s) { return reFile(s, false); }, "an exe file name");
        ck.string(*g, "module", "game", [](std::string_view s) { return reFile(s, true); }, "an exe or dll file name");
        for (const char* k : {"steam_appid", "gog_id"}) {
            const Value* v = g->find(k);
            if (v && !(isInt(v) && !lt(numOf(*v), intX(1))))
                ck.err("game", format("\"%s\" must be a positive integer", k));
        }
        ck.string(*g, "epic_id", "game", reText, "plain ASCII text");
        if (const Value* b = g->find("builds")) {
            if (!b->isArray()) ck.err("game", "\"builds\" must be a list");
            else {
                for (size_t i = 0; i < b->items().size(); ++i) {
                    const Value& item = b->items()[i];
                    const std::string w = format("game.builds[%zu]", i);
                    if (!item.isObject()) {
                        ck.err(w, "must be an object");
                        continue;
                    }
                    ck.keys(item, w, kBuildRequired, kBuildOptional);
                    ck.text(item, "label", w);
                    ck.string(item, "pe_timestamp", w, reHex32, "a hex number like 0x6B09C8BC");
                    ck.string(item, "size_of_image", w, reHex32, "a hex number like 0x24A1000");
                }
            }
        }
    }
    // trainer
    const Value* t = doc.find("trainer");
    if (t && !t->isObject()) ck.err("trainer", "must be an object");
    else if (t) {
        ck.keys(*t, "trainer", kTrainerRequired, kTrainerOptional);
        ck.string(*t, "version", "trainer", reVersion, "a version like 1.2.0");
        ck.text(*t, "author", "trainer");
        ck.string(*t, "updated", "trainer", reDate, "a date like 2026-12-13");
        if (const Value* m = t->find("multiplayer"); m && !(m->isString() && contains(kMultiplayer, m->asString())))
            ck.err("trainer", "\"multiplayer\" must be one of " + join(kMultiplayer, ", "));
        if (const Value* p = t->find("plugin"); p && !p->isNull() && !(p->isString() && rePlugin(p->asString())))
            ck.err("trainer", "\"plugin\" must be null or a DLL name without .dll (letters, digits, _ and -)");
    }
    if (doc.has("signatures")) ck.string(doc, "signatures", "top level", anyStr, "");
    // values
    const Value* vals = doc.find("values");
    if (vals && !vals->isObject()) ck.err("values", "must be an object");
    else if (vals) {
        for (const auto& [name, v] : vals->members()) {
            const std::string w = "value " + name;
            if (!reName(name)) ck.err(w, "bad name (letters, digits and _, not starting with a digit)");
            if (!v.isObject()) {
                ck.err(w, "must be an object");
                continue;
            }
            ck.keys(v, w, {"type", "address"}, {});
            if (const Value* tp = v.find("type"); tp && !(tp->isString() && contains(kTypes, tp->asString())))
                ck.err(w, "\"type\" must be one of " + join(kTypes, " "));
            ck.string(v, "address", w, anyStr, "");
        }
    }
    // categories
    const Value* cats = doc.find("categories");
    if (cats && !cats->isArray()) ck.err("categories", "must be a list");
    else if (cats) {
        for (size_t i = 0; i < cats->items().size(); ++i) {
            const Value& c = cats->items()[i];
            std::string w = format("categories[%zu]", i);
            if (!c.isObject()) {
                ck.err(w, "must be an object");
                continue;
            }
            if (const std::string* id = str(c.find("id")); id && !id->empty()) w = "category " + *id;
            ck.keys(c, w, {"id", "name"}, {});
            ck.string(c, "id", w, reId, "an id (lowercase letters, digits and _)");
            ck.text(c, "name", w);
            if (const std::string* id = str(c.find("id")); id && reId(*id)) {
                const int std = standardCategoryIndex(*id);
                const std::string* name = str(c.find("name"));
                if (std < 0)
                    ck.err(w, "\"id\" " + pyRepr(*id) + " is not a standard category (" + standardCategoryIds() + ")");
                else if (name && !name->empty() && reText(*name) && *name != kStandardCategories[static_cast<size_t>(std)].name)
                    ck.err(w, std::string("\"name\" must be \"") + kStandardCategories[static_cast<size_t>(std)].name +
                                  "\" (the standard name of category " + *id + ")");
            }
        }
    }
    // cheats
    const Value* cheats = doc.find("cheats");
    if (cheats && !cheats->isArray()) ck.err("cheats", "must be a list");
    else if (cheats) {
        for (size_t i = 0; i < cheats->items().size(); ++i)
            structureCheat(ck, cheats->items()[i], whereCheat(cheats->items()[i], i));
    }
    return ck.problems;
}

std::vector<Problem> validate(const Value& doc, const SigsFile* sigs, const std::string& sigsError)
{
    std::vector<Problem> problems = validateStructure(doc);
    if (!doc.isObject()) return problems;
    Checker ck;
    if (!sigsError.empty()) ck.err("signatures", sigsError);
    static const Value emptyObj = Value::object();
    static const Value emptyArr = Value::array();
    const Value* vp = doc.find("values");
    const Value& vals = vp && vp->isObject() ? *vp : emptyObj;
    const Value* cp = doc.find("categories");
    const Value& cats = cp && cp->isArray() ? *cp : emptyArr;
    const Value* chp = doc.find("cheats");
    const Value& cheats = chp && chp->isArray() ? *chp : emptyArr;
    const Value* tp = doc.find("trainer");
    const Value& trainer = tp && tp->isObject() ? *tp : emptyObj;

    std::map<std::string, std::string> sigNamesStore;
    const std::map<std::string, std::string>* sigNames = nullptr;
    if (sigs) {
        for (const SigEntry& e : sigs->entries) sigNamesStore[detail::lower(e.name)] = e.name;
        sigNames = &sigNamesStore;
    }
    {
        const Value* mp = trainer.find("multiplayer");
        const Value* pl = trainer.find("plugin");
        const bool hasPlugin = pl && !pl->isNull() && !(pl->isString() && pl->asString().empty()) &&
                               !(pl->isBool() && !pl->asBool()) && !(pl->isNumber() && pl->asDouble() == 0) &&
                               !((pl->isArray() || pl->isObject()) && pl->size() == 0);
        if (mp && mp->isString() && mp->asString() == "plugin" && !hasPlugin)
            ck.err("trainer", "multiplayer \"plugin\" needs a \"plugin\" DLL");
    }
    // capture signatures: the rules that need no exe
    if (sigs) {
        for (const SigEntry& e : sigs->entries) {
            if (!e.isCapture) continue;
            for (const std::string& msg : captureProblems(e)) ck.err("signature " + e.name, msg);
        }
    }
    // values: address syntax, references, signatures
    std::vector<std::pair<std::string, std::vector<std::string>>> deps;
    for (const auto& [name, v] : vals.members()) {
        std::vector<std::string> refs;
        if (v.isObject()) {
            const std::string* addr = str(v.find("address"));
            if (addr) {
                try {
                    refs = Expr::parse(*addr).refs();
                } catch (const ExprError&) {
                }
            }
        }
        deps.emplace_back(name, refs);
        if (!v.isObject()) continue;
        const std::string* addr = str(v.find("address"));
        if (!addr || addr->empty()) continue;
        const std::string w = "value " + name;
        Expr e;
        try {
            e = Expr::parse(*addr);
        } catch (const ExprError& ex) {
            ck.err(w, std::string("address: ") + ex.what());
            continue;
        }
        for (const std::string& r : e.refs()) {
            const Value* tgt = vals.find(r);
            if (r == name) ck.err(w, "address refers to itself (${" + r + "})");
            else if (!tgt || !tgt->isObject()) ck.err(w, "address uses ${" + r + "}, but there is no value " + r);
            else if (const std::string* tt = str(tgt->find("type")); tt && (*tt == "f32" || *tt == "f64"))
                ck.err(w, "address uses ${" + r + "}, a " + *tt + " value; ${} needs an integer type");
        }
        if (sigNames) {
            for (const std::string& s : e.signatures()) {
                auto it = sigNames->find(detail::lower(s));
                if (it == sigNames->end()) ck.err(w, "signature " + s + " is not in the sigs.ini file");
                else if (it->second != s) ck.warn(w, "signature " + s + " is spelled " + it->second + " in the sigs.ini file");
            }
        }
    }
    for (const auto& cyc : findCycles(deps))
        if (cyc.size() > 2) ck.err("value " + cyc[0], "${} references form a cycle: " + join(cyc, " -> "));
    // categories
    std::vector<std::string> catIds;
    for (const Value& c : cats.items()) {
        if (!c.isObject()) continue;
        if (const std::string* id = str(c.find("id"))) {
            if (contains(catIds, *id)) ck.err("category " + *id, "id is used twice");
            catIds.push_back(*id);
        }
    }
    {
        std::vector<int> order;   // standard positions of the (distinct) standard ids, in file order
        std::set<std::string> seen;
        for (const std::string& id : catIds) {
            const int at = standardCategoryIndex(id);
            if (at >= 0 && seen.insert(id).second) order.push_back(at);
        }
        if (!std::is_sorted(order.begin(), order.end()))
            ck.err("categories", "must be in the standard order: " + standardCategoryIds());
    }
    std::set<std::string> usedCats;
    // cheats
    std::vector<std::pair<std::string, const Value*>> ids;   // first cheat of each id, in order
    auto findId = [&ids](const std::string& id) -> const Value* {
        for (const auto& [k, v] : ids)
            if (k == id) return v;
        return nullptr;
    };
    for (const Value& c : cheats.items()) {
        if (!c.isObject()) continue;
        if (const std::string* id = str(c.find("id"))) {
            if (findId(*id)) ck.err("cheat " + *id, "id is used twice");
            else ids.emplace_back(*id, &c);
        }
    }
    std::vector<std::pair<std::string, std::string>> hotkeys;
    for (size_t i = 0; i < cheats.items().size(); ++i) {
        const Value& c = cheats.items()[i];
        if (!c.isObject()) continue;
        const std::string w = whereCheat(c, i);
        if (const std::string* cat = str(c.find("category"))) {
            usedCats.insert(*cat);
            if (!contains(catIds, *cat)) ck.err(w, "category " + *cat + " does not exist (add it to \"categories\")");
        }
        if (const std::string* hk = str(c.find("hotkey")); hk && isHotkeyText(*hk)) {
            std::vector<std::string> parts;
            size_t s = 0;
            for (;;) {
                const size_t p = hk->find('+', s);
                if (p == std::string::npos) { parts.push_back(hk->substr(s)); break; }
                parts.push_back(hk->substr(s, p - s));
                s = p + 1;
            }
            std::vector<std::string> mods(parts.begin(), parts.end() - 1);
            std::set<std::string> uniq(mods.begin(), mods.end());
            if (uniq.size() != mods.size()) ck.err(w, "hotkey " + *hk + " repeats a modifier");
            std::sort(mods.begin(), mods.end());
            mods.push_back(parts.back());
            const std::string key = detail::lower(join(mods, "+"));
            auto it = std::find_if(hotkeys.begin(), hotkeys.end(), [&](const auto& kv) { return kv.first == key; });
            if (it != hotkeys.end()) ck.err(w, "hotkey " + *hk + " is also used by cheat " + it->second);
            else hotkeys.emplace_back(key, c.has("id") ? plain(c.find("id")) : "?");
        }
        if (const Value* req = c.find("requires"); req && req->isArray()) {
            const Value* myId = c.find("id");
            for (const Value& r : req->items()) {
                const std::string rs = plain(&r);
                if (myId && r.dump() == myId->dump()) ck.err(w, "requires itself");
                else if (!r.isString() || !findId(r.asString())) ck.err(w, "requires cheat " + rs + ", which does not exist");
                else {
                    const std::string* rc = str(findId(r.asString())->find("control"));
                    if (!rc || *rc != "toggle")
                        ck.err(w, "requires cheat " + rs + ", which is not a toggle (only toggles are on or off)");
                }
            }
        }
        if (const Value* part = c.find("part_of"); part && part->isString()) {
            const Value* lead = findId(part->asString());
            const auto isToggle = [](const Value& v) { const std::string* ctl = str(v.find("control")); return ctl && *ctl == "toggle"; };
            if (!lead) ck.err(w, "part of cheat " + part->asString() + ", which does not exist");
            else if (!isToggle(*lead) || !isToggle(c)) ck.err(w, "part of cheat " + part->asString() + ", but both must be toggles");
            else if (lead->has("part_of")) ck.err(w, "part of cheat " + part->asString() + ", which is a part itself");
            if (c.has("hotkey") || c.has("requires")) ck.err(w, "a part has no \"hotkey\" or \"requires\" of its own");
        }
        semanticCheat(ck, c, w, vals, trainer, sigNames, sigs);
    }
    // requires cycles
    std::vector<std::pair<std::string, std::vector<std::string>>> graph;
    for (const auto& [cid, c] : ids) {
        std::vector<std::string> d;
        if (const Value* req = c->find("requires"); req && req->isArray())
            for (const Value& r : req->items())
                if (r.isString() && findId(r.asString()) && !contains(d, r.asString())) d.push_back(r.asString());
        graph.emplace_back(cid, d);
    }
    for (const auto& cyc : findCycles(graph))
        if (cyc.size() > 2) ck.err("cheat " + cyc[0], "\"requires\" forms a cycle: " + join(cyc, " -> "));
    for (const std::string& cid : catIds)
        if (!usedCats.count(cid)) ck.err("category " + cid, "no cheat uses it (list only the categories that have cheats)");
    problems.insert(problems.end(), ck.problems.begin(), ck.problems.end());
    return problems;
}

// ------------------------------------------------------------------ model
namespace {

uint32_t hex32(const Value* v)
{
    if (!v || !v->isString() || !reHex32(v->asString())) return 0;
    return static_cast<uint32_t>(std::stoul(v->asString().substr(2), nullptr, 16));
}

void buildModel(CheatFile& cf)
{
    const Value& d = cf.doc;
    if (const Value* f = d.find("format"); f && f->isIntegral()) cf.format = static_cast<int>(f->asDouble());
    if (const Value* g = d.find("game"); g && g->isObject()) {
        auto s = [g](const char* k) { const std::string* p = str(g->find(k)); return p ? *p : std::string(); };
        cf.game.id = s("id");
        cf.game.name = s("name");
        cf.game.process = s("process");
        cf.game.module = s("module");
        cf.game.epicId = s("epic_id");
        if (const Value* v = g->find("steam_appid"); v && v->isIntegral()) cf.game.steamAppId = static_cast<int64_t>(v->asDouble());
        if (const Value* v = g->find("gog_id"); v && v->isIntegral()) cf.game.gogId = static_cast<int64_t>(v->asDouble());
        if (const Value* b = g->find("builds"); b && b->isArray()) {
            for (const Value& item : b->items()) {
                if (!item.isObject()) continue;
                GameBuild gb;
                if (const std::string* l = str(item.find("label"))) gb.label = *l;
                gb.peTimestamp = hex32(item.find("pe_timestamp"));
                gb.sizeOfImage = hex32(item.find("size_of_image"));
                cf.game.builds.push_back(gb);
            }
        }
    }
    if (const Value* t = d.find("trainer"); t && t->isObject()) {
        auto s = [t](const char* k) { const std::string* p = str(t->find(k)); return p ? *p : std::string(); };
        cf.trainer.version = s("version");
        cf.trainer.author = s("author");
        cf.trainer.updated = s("updated");
        cf.trainer.plugin = s("plugin");
        const std::string mp = s("multiplayer");
        cf.trainer.multiplayer = mp == "local" ? Multiplayer::Local : mp == "plugin" ? Multiplayer::Plugin : Multiplayer::Blocked;
    }
    if (const std::string* s = str(d.find("signatures"))) cf.signatures = *s;
    if (const Value* vals = d.find("values"); vals && vals->isObject()) {
        for (const auto& [name, v] : vals->members()) {
            if (!v.isObject()) continue;
            ValueDef vd;
            vd.name = name;
            const std::string* tp = str(v.find("type"));
            const auto t = tp ? parseValueType(*tp) : std::nullopt;
            if (!t) continue;
            vd.type = *t;
            if (const std::string* a = str(v.find("address"))) vd.address = *a;
            try {
                vd.expr = Expr::parse(vd.address);
            } catch (const ExprError&) {
            }
            cf.values.push_back(std::move(vd));
        }
    }
    if (const Value* cats = d.find("categories"); cats && cats->isArray()) {
        for (const Value& c : cats->items()) {
            if (!c.isObject()) continue;
            Category cat;
            if (const std::string* p = str(c.find("id"))) cat.id = *p;
            if (const std::string* p = str(c.find("name"))) cat.name = *p;
            cf.categories.push_back(cat);
        }
    }
    if (const Value* cheats = d.find("cheats"); cheats && cheats->isArray()) {
        for (const Value& c : cheats->items()) {
            if (!c.isObject()) continue;
            Cheat ch;
            auto s = [&c](const char* k) { const std::string* p = str(c.find(k)); return p ? *p : std::string(); };
            auto n = [&c](const char* k) { const Value* p = c.find(k); return p && p->isNumber() ? *p : Value(); };
            ch.id = s("id");
            ch.name = s("name");
            ch.category = s("category");
            ch.description = s("description");
            ch.warning = s("warning");
            ch.hotkey = s("hotkey");
            ch.partOf = s("part_of");
            const std::string ctl = s("control"), act = s("action");
            for (size_t i = 0; i < kControls.size(); ++i)
                if (kControls[i] == ctl) ch.control = static_cast<Control>(i);
            for (size_t i = 0; i < kActions.size(); ++i)
                if (kActions[i] == act) ch.action = static_cast<Action>(i);
            if (const Value* r = c.find("requires"); r && r->isArray())
                for (const Value& x : r->items())
                    if (x.isString()) ch.requiredCheats.push_back(x.asString());
            ch.value = s("value");
            ch.to = n("to");
            ch.on = n("on");
            ch.off = n("off");
            ch.min = n("min");
            ch.max = n("max");
            ch.step = n("step");
            ch.amount = n("amount");
            if (const Value* m = c.find("mask"); m && m->isIntegral()) {
                ch.mask = m->numKind() == json::NumKind::Double ? static_cast<uint64_t>(m->asDouble()) : m->asUInt64();
            }
            ch.site = s("site");
            parseHexBytes(s("bytes"), ch.bytes);
            parseOriginalBytes(s("original"), ch.original, ch.originalAny);
            if (c.has("cave")) parseCaveText(s("cave"), ch.cave);
            if (const Value* o = c.find("options"); o && o->isArray()) {
                for (const Value& item : o->items()) {
                    if (!item.isObject()) continue;
                    SelectOption so;
                    if (const std::string* p = str(item.find("name"))) so.name = *p;
                    if (const Value* p = item.find("value"); p && p->isNumber()) so.value = *p;
                    ch.options.push_back(so);
                }
            }
            ch.pluginCommand = s("plugin_command");
            if (const Value* a = c.find("args")) {
                ch.args = *a;
                ch.hasArgs = true;
            }
            cf.cheats.push_back(std::move(ch));
        }
    }
}

}  // namespace

LoadResult loadCheatFileText(std::string_view text, const std::filesystem::path& baseDir)
{
    LoadResult r;
    json::Error jerr;
    if (!json::parse(text, r.file.doc, jerr)) {
        r.problems.push_back({Problem::Level::Error, "", "not valid JSON: " + jerr.str()});
        return r;
    }
    std::string sigsError;
    const SigsFile* sigs = nullptr;
    const Value* sv = r.file.doc.isObject() ? r.file.doc.find("signatures") : nullptr;
    if (!sv || !sv->isString() || sv->asString().empty()) {
        sigsError = "\"signatures\" is not set";
    } else {
        r.file.sigsPath = (baseDir / detail::widen(sv->asString())).lexically_normal();
        std::error_code ec;
        if (!std::filesystem::is_regular_file(r.file.sigsPath, ec)) {
            sigsError = "sigs.ini not found: " + detail::narrow(r.file.sigsPath.wstring());
        } else if (!SigsFile::load(r.file.sigsPath, r.file.sigs, sigsError)) {
            // message set by load
        } else {
            sigs = &r.file.sigs;
        }
    }
    r.problems = validate(r.file.doc, sigs, sigsError);
    buildModel(r.file);
    return r;
}

LoadResult loadCheatFile(const std::filesystem::path& path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        LoadResult r;
        r.file.path = path;
        r.problems.push_back({Problem::Level::Error, "", "cheat file not found: " + detail::narrow(path.wstring())});
        return r;
    }
    const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    LoadResult r = loadCheatFileText(text, path.parent_path());
    r.file.path = path;
    return r;
}

}  // namespace paradox
