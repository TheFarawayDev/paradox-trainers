#include "core/settings.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

namespace paradox::app {
namespace {

std::string trim(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

// Removes a trailing "; comment" (keys and hotkey texts never contain ';').
std::string stripComment(const std::string& s)
{
    const size_t p = s.find(';');
    return p == std::string::npos ? s : s.substr(0, p);
}

bool isKeyChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-'; }

std::string oneLine(std::string s)
{
    for (char& c : s)
        if (c == '\r' || c == '\n') c = ' ';
    return s;
}

}  // namespace

std::filesystem::path settingsRoot(const std::filesystem::path& override)
{
    if (!override.empty()) return override;
    wchar_t buf[32768];
    const DWORD n = GetEnvironmentVariableW(L"PARADOX_SETTINGS_DIR", buf, static_cast<DWORD>(std::size(buf)));
    if (n > 0 && n < std::size(buf)) return std::filesystem::path(std::wstring(buf, n));
    PWSTR appData = nullptr;
    std::filesystem::path root;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData)) && appData) root = std::filesystem::path(appData) / L"Paradox";
    if (appData) CoTaskMemFree(appData);
    if (root.empty()) root = std::filesystem::temp_directory_path() / L"Paradox";
    return root;
}

std::string safeGameId(const std::string& gameId)
{
    std::string id;
    for (char c : gameId) {
        const char l = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        id.push_back((std::isalnum(static_cast<unsigned char>(l)) || l == '-' || l == '_') ? l : '_');
    }
    if (id.empty()) id = "unknown";
    if (id.size() > 64) id.resize(64);
    return id;
}

std::filesystem::path gameSettingsPath(const std::filesystem::path& root, const std::string& gameId)
{
    return root / L"games" / (safeGameId(gameId) + ".ini");
}

std::string presetName(const std::string& typed)
{
    std::string s;
    for (const char c : typed) {
        const unsigned char u = static_cast<unsigned char>(c);
        s.push_back(u < 0x20 || c == '|' || c == ';' || c == '#' || c == '=' ? ' ' : c);
    }
    s = trim(s);
    if (s.size() > kMaxPresetName) {
        s.resize(kMaxPresetName);
        while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80) s.pop_back();   // not inside a UTF-8 character
        if (!s.empty() && static_cast<unsigned char>(s.back()) >= 0xC0) s.pop_back();
        s = trim(s);
    }
    return s;
}

namespace {

bool sameName(const std::string& a, const std::string& b)
{
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
}

}  // namespace

const CheatPreset* GameSettings::findPreset(const std::string& name) const
{
    const std::string n = presetName(name);
    for (const CheatPreset& p : presets)
        if (sameName(p.name, n)) return &p;
    return nullptr;
}

bool GameSettings::savePreset(const std::string& name, std::vector<std::string> on)
{
    const std::string n = presetName(name);
    if (n.empty()) return false;
    std::sort(on.begin(), on.end());
    on.erase(std::unique(on.begin(), on.end()), on.end());
    for (CheatPreset& p : presets)
        if (sameName(p.name, n)) {
            p.name = n;
            p.on = std::move(on);
            return true;
        }
    if (presets.size() >= kMaxPresets) return false;
    presets.push_back({n, std::move(on)});
    return true;
}

bool GameSettings::removePreset(const std::string& name)
{
    const std::string n = presetName(name);
    const size_t before = presets.size();
    std::erase_if(presets, [&](const CheatPreset& p) { return sameName(p.name, n); });
    return presets.size() != before;
}

PresetPlan planPreset(const CheatPreset& preset, const std::vector<PresetSwitch>& switches)
{
    PresetPlan plan;
    auto wanted = [&](const std::string& id) { return std::find(preset.on.begin(), preset.on.end(), id) != preset.on.end(); };
    for (const PresetSwitch& s : switches) {
        if (wanted(s.id)) {
            if (s.on) continue;
            if (!s.available || s.needsWarning) plan.skipped.push_back(s.id);
            else plan.turnOn.push_back(s.id);
        } else if (s.on) {
            plan.turnOff.push_back(s.id);
        }
    }
    for (const std::string& id : preset.on)
        if (std::none_of(switches.begin(), switches.end(), [&](const PresetSwitch& s) { return s.id == id; })) plan.skipped.push_back(id);
    return plan;
}

bool GameSettings::isPinned(const std::string& cheatId) const
{
    return std::find(pinned.begin(), pinned.end(), cheatId) != pinned.end();
}

bool GameSettings::setPinned(const std::string& cheatId, bool on)
{
    if (cheatId.empty() || !std::all_of(cheatId.begin(), cheatId.end(), isKeyChar) || isPinned(cheatId) == on) return false;
    if (on) {
        if (pinned.size() >= kMaxPinned) return false;
        pinned.push_back(cheatId);
    } else {
        std::erase(pinned, cheatId);
    }
    return true;
}

void GameSettings::setHotkey(const std::string& cheatId, const std::string& text, const std::string& fileDefault)
{
    if (text == fileDefault) hotkeys.erase(cheatId);
    else hotkeys[cheatId] = text;
}

bool loadGameSettings(const std::filesystem::path& file, GameSettings& out, std::string* err)
{
    out = GameSettings{};
    std::error_code ec;
    if (!std::filesystem::exists(file, ec)) return true;
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        if (err) *err = "cannot read " + file.filename().string();
        return false;
    }
    std::string section;
    std::string line;
    bool first = true;
    while (std::getline(in, line)) {
        if (first && line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF && static_cast<unsigned char>(line[1]) == 0xBB &&
            static_cast<unsigned char>(line[2]) == 0xBF)
            line.erase(0, 3);
        first = false;
        const std::string t = trim(line);
        if (t.empty() || t[0] == ';' || t[0] == '#') continue;
        if (t.front() == '[') {
            const size_t close = t.find(']');
            section = trim(t.substr(1, close == std::string::npos ? std::string::npos : close - 1));
            std::transform(section.begin(), section.end(), section.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            continue;
        }
        const size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trim(t.substr(0, eq));
        const std::string value = trim(stripComment(t.substr(eq + 1)));
        if (key.empty() || !std::all_of(key.begin(), key.end(), isKeyChar)) continue;
        if (section == "presets") {
            // <n> = <name> | <id>, <id>
            const size_t bar = value.rfind('|');
            if (bar == std::string::npos) continue;
            std::vector<std::string> ids;
            std::string id;
            std::istringstream list(value.substr(bar + 1));
            while (std::getline(list, id, ',')) {
                id = trim(id);
                if (!id.empty() && std::all_of(id.begin(), id.end(), isKeyChar)) ids.push_back(id);
            }
            out.savePreset(value.substr(0, bar), std::move(ids));
        } else if (section == "pinned" && key == "cheats") {
            // cheats = <id>, <id>
            std::string id;
            std::istringstream list(value);
            while (std::getline(list, id, ',')) out.setPinned(trim(id), true);
        } else if (section == "hotkeys") {
            out.hotkeys[key] = value;
        } else if (section == "warnings") {
            out.warningsAccepted[key] = value == "1" || value == "true" || value == "yes";
        } else if (section == "options" && key == "remember_cheats") {
            out.rememberCheats = value == "1" || value == "true" || value == "yes" || value == "on";
        } else if (section == "restore") {
            if (!value.empty()) out.restore[key] = value;
        } else {
            auto it = std::find_if(out.other.begin(), out.other.end(), [&](const auto& s) { return s.first == section; });
            if (it == out.other.end()) {
                out.other.push_back({section, {}});
                it = std::prev(out.other.end());
            }
            it->second.push_back({key, value});
        }
    }
    return true;
}

bool saveGameSettings(const std::filesystem::path& file, const GameSettings& s, std::string* err)
{
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    std::ostringstream os;
    os << "; " << (s.comment.empty() ? std::string("Paradox game settings") : oneLine(s.comment)) << "\r\n";
    os << "; Written by Paradox. An empty hotkey removes the cheat file's key.\r\n";
    os << "\r\n[hotkeys]\r\n";
    for (const auto& [id, key] : s.hotkeys) os << id << " = " << oneLine(key) << "\r\n";
    bool anyWarning = false;
    for (const auto& [id, ok] : s.warningsAccepted) anyWarning |= ok;
    if (anyWarning) {
        os << "\r\n[warnings]\r\n";
        for (const auto& [id, ok] : s.warningsAccepted)
            if (ok) os << id << " = 1\r\n";
    }
    if (s.rememberCheats) os << "\r\n[options]\r\nremember_cheats = 1\r\n";
    if (s.rememberCheats && !s.restore.empty()) {
        os << "\r\n[restore]\r\n";
        for (const auto& [id, v] : s.restore) os << id << " = " << oneLine(v) << "\r\n";
    }
    if (!s.presets.empty()) {
        os << "\r\n[presets]\r\n";
        size_t n = 0;
        for (const CheatPreset& p : s.presets) {
            os << ++n << " = " << presetName(p.name) << " |";
            for (size_t i = 0; i < p.on.size(); ++i) os << (i ? ", " : " ") << p.on[i];
            os << "\r\n";
        }
    }
    if (!s.pinned.empty()) {
        os << "\r\n[pinned]\r\ncheats =";
        for (size_t i = 0; i < s.pinned.size(); ++i) os << (i ? ", " : " ") << s.pinned[i];
        os << "\r\n";
    }
    for (const auto& [section, keys] : s.other) {
        os << "\r\n[" << section << "]\r\n";
        for (const auto& [k, v] : keys) os << k << " = " << oneLine(v) << "\r\n";
    }
    const std::string text = os.str();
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

HotkeyPlan planHotkeys(const std::map<std::string, std::string>& fileKeys, const GameSettings& s)
{
    HotkeyPlan plan;
    for (const auto& [id, key] : s.hotkeys) {
        const auto it = fileKeys.find(id);
        if (it == fileKeys.end() || it->second == key) continue;
        if (!it->second.empty()) plan.clear.push_back(id);
        if (!key.empty()) plan.set.push_back({id, key});
    }
    return plan;
}

}  // namespace paradox::app
