// Paradox.ini: flat key = value settings (case-insensitive keys), thread-safe.
// A "[ui]" section header on load prefixes following keys ("ui.toggle_key"); Save writes flat keys.
// Getters record their default when a key is missing, so the saved file lists every setting in use.
#include "core/core.h"

#include <windows.h>

#include <cctype>
#include <cerrno>
#include <charconv>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>

namespace sc::cfg {
namespace {

std::string Lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string_view Trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

struct ILess {
    bool operator()(const std::string& a, const std::string& b) const {
        const size_t n = a.size() < b.size() ? a.size() : b.size();
        for (size_t i = 0; i < n; ++i) {
            const int ca = std::tolower(static_cast<unsigned char>(a[i]));
            const int cb = std::tolower(static_cast<unsigned char>(b[i]));
            if (ca != cb) return ca < cb;
        }
        return a.size() < b.size();
    }
};

std::mutex                                  g_mutex;
std::mutex                                  g_saveMutex;   // serialises writers of the shared .tmp file
std::map<std::string, std::string, ILess>   g_values;
std::wstring                                g_path;

// Returns the raw value or nullptr; must hold g_mutex.
const std::string* Lookup(const char* key) {
    auto it = g_values.find(key);
    return it == g_values.end() ? nullptr : &it->second;
}

std::string FloatToString(float v) {
    char buf[64];
    auto r = std::to_chars(buf, buf + sizeof buf, v);
    return r.ec == std::errc() ? std::string(buf, r.ptr) : std::string("0");
}

bool ParseInt(const std::string& s, int& out) {
    std::string_view t = Trim(s);
    if (t.empty()) return false;
    std::string tmp(t);
    // Decimal, or hex with a 0x prefix. (Base 0 would read "010" as octal 8 and reject "09".)
    const size_t signLen = (tmp[0] == '-' || tmp[0] == '+') ? 1 : 0;
    const bool hex = tmp.size() > signLen + 2 && tmp[signLen] == '0' && (tmp[signLen + 1] == 'x' || tmp[signLen + 1] == 'X');
    char* end = nullptr;
    errno = 0;
    const long long v = std::strtoll(tmp.c_str(), &end, hex ? 16 : 10);
    if (errno != 0 || !end || *end != '\0' || v < INT_MIN || v > INT_MAX) return false;
    out = static_cast<int>(v);
    return true;
}

bool ParseFloat(const std::string& s, float& out) {
    std::string_view t = Trim(s);
    if (!t.empty() && t.front() == '+') t.remove_prefix(1);
    if (t.empty()) return false;
    float v = 0;
    auto r = std::from_chars(t.data(), t.data() + t.size(), v);
    if (r.ec != std::errc() || r.ptr != t.data() + t.size()) return false;
    out = v;
    return true;
}

bool ParseBool(const std::string& s, bool& out) {
    const std::string l = Lower(Trim(s));
    if (l == "1" || l == "true" || l == "yes" || l == "on") { out = true; return true; }
    if (l == "0" || l == "false" || l == "no" || l == "off") { out = false; return true; }
    return false;
}

} // namespace

void Load(const std::wstring& path) {
    std::map<std::string, std::string, ILess> values;
    std::string text;
    bool found = false;
    if (FILE* f = _wfopen(path.c_str(), L"rb")) {
        found = true;
        char buf[8192];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
        std::fclose(f);
    }
    if (text.size() >= 3 && text.compare(0, 3, "\xEF\xBB\xBF") == 0) text.erase(0, 3);

    std::string prefix;
    size_t pos = 0;
    int lineNo = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        const std::string_view line = Trim(std::string_view(text).substr(pos, nl - pos));
        pos = nl + 1;
        ++lineNo;
        if (line.empty() || line.front() == ';' || line.front() == '#') continue;
        if (line.front() == '[') {
            const size_t close = line.find(']');
            const std::string_view sec = close == std::string_view::npos ? std::string_view{} : Trim(line.substr(1, close - 1));
            prefix = sec.empty() ? std::string() : std::string(sec) + ".";
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string_view::npos) {
            SC_WARN("core", "config line %d: expected 'key = value'", lineNo);
            continue;
        }
        const std::string_view key = Trim(line.substr(0, eq));
        if (key.empty()) continue;
        values[prefix + std::string(key)] = std::string(Trim(line.substr(eq + 1)));
    }

    std::lock_guard lk(g_mutex);
    g_values = std::move(values);
    g_path = path;
    if (found) SC_INFO("core", "config: %zu keys from %s", g_values.size(), Utf8(path).c_str());
    else SC_INFO("core", "config: %s not found, using defaults", Utf8(path).c_str());
}

void Save() {
    std::string out = "; Paradox settings (key = value). Edit while the game is closed, or use the in-game Settings page.\n";
    std::wstring path;
    // Held across snapshot + write so the newest snapshot is always the one that lands on disk.
    std::lock_guard saveLk(g_saveMutex);
    {
        std::lock_guard lk(g_mutex);
        if (g_path.empty()) {
            SC_WARN("core", "config: Save called before Load");
            return;
        }
        path = g_path;
        std::string lastGroup;
        for (const auto& [k, v] : g_values) {
            const size_t dot = k.find('.');
            const std::string group = Lower(dot == std::string::npos ? std::string() : k.substr(0, dot));
            if (group != lastGroup) { out += "\n"; lastGroup = group; }
            out += k + " = " + v + "\n";
        }
    }
    const std::wstring tmp = path + L".tmp";
    FILE* f = _wfopen(tmp.c_str(), L"wb");
    bool ok = f != nullptr;
    if (f) {
        ok = std::fwrite(out.data(), 1, out.size(), f) == out.size();
        ok = (std::fclose(f) == 0) && ok;
    }
    if (ok) ok = MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    if (!ok) {
        DeleteFileW(tmp.c_str());
        SC_ERROR("core", "config: cannot write %s", Utf8(path).c_str());
    }
}

int GetInt(const char* key, int def) {
    if (!key) return def;
    std::lock_guard lk(g_mutex);
    if (const std::string* v = Lookup(key)) {
        int out = def;
        return ParseInt(*v, out) ? out : def;
    }
    g_values[key] = std::to_string(def);
    return def;
}

float GetFloat(const char* key, float def) {
    if (!key) return def;
    std::lock_guard lk(g_mutex);
    if (const std::string* v = Lookup(key)) {
        float out = def;
        return ParseFloat(*v, out) ? out : def;
    }
    g_values[key] = FloatToString(def);
    return def;
}

bool GetBool(const char* key, bool def) {
    if (!key) return def;
    std::lock_guard lk(g_mutex);
    if (const std::string* v = Lookup(key)) {
        bool out = def;
        return ParseBool(*v, out) ? out : def;
    }
    g_values[key] = def ? "1" : "0";
    return def;
}

std::string GetStr(const char* key, const char* def) {
    if (!key) return def ? def : "";
    std::lock_guard lk(g_mutex);
    if (const std::string* v = Lookup(key)) return *v;
    std::string d = def ? def : "";
    g_values[key] = d;
    return d;
}

void SetInt(const char* key, int v) {
    if (!key) return;
    std::lock_guard lk(g_mutex);
    g_values[key] = std::to_string(v);
}

void SetFloat(const char* key, float v) {
    if (!key) return;
    std::lock_guard lk(g_mutex);
    g_values[key] = FloatToString(v);
}

void SetBool(const char* key, bool v) {
    if (!key) return;
    std::lock_guard lk(g_mutex);
    g_values[key] = v ? "1" : "0";
}

void SetStr(const char* key, const std::string& v) {
    if (!key) return;
    // Values are single-line; newlines would corrupt the file.
    std::string clean = v;
    for (char& c : clean)
        if (c == '\r' || c == '\n') c = ' ';
    std::lock_guard lk(g_mutex);
    g_values[key] = std::string(Trim(clean));
}

} // namespace sc::cfg
