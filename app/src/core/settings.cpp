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
        if (section == "hotkeys") {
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
