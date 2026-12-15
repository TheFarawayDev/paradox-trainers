#include "core/playtime.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <fstream>

#include "core/model.h"
#include "core/settings.h"

namespace paradox::app {
namespace {

std::string trim(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

bool isDate(const std::string& s)
{
    int64_t d = 0;
    return dayNumber(s, d);
}

}  // namespace

// ============================================================================ counting
PlayRecord PlayTimes::get(const std::string& gameId) const
{
    const auto it = records_.find(safeGameId(gameId));
    return it == records_.end() ? PlayRecord{} : it->second;
}

void PlayTimes::set(const std::string& gameId, const PlayRecord& r)
{
    PlayRecord clean = r;
    if (!isDate(clean.lastPlayed)) clean.lastPlayed.clear();
    records_[safeGameId(gameId)] = clean;
}

bool PlayTimes::advance(const std::vector<std::string>& running, int64_t nowMs, const std::string& today)
{
    if (lastSaveMs_ < 0) lastSaveMs_ = nowMs;
    std::vector<std::string> ids;
    for (const std::string& id : running) {
        const std::string key = safeGameId(id);
        if (std::find(ids.begin(), ids.end(), key) == ids.end()) ids.push_back(key);
    }
    // A game that is no longer running: its session ends at the last step it was seen at.
    bool stopped = false;
    for (auto it = sessions_.begin(); it != sessions_.end();) {
        if (std::find(ids.begin(), ids.end(), it->first) == ids.end()) {
            it = sessions_.erase(it);
            stopped = true;
        } else {
            ++it;
        }
    }
    for (const std::string& key : ids) {
        PlayRecord& rec = records_[key];
        const auto it = sessions_.find(key);
        if (it == sessions_.end()) {
            sessions_[key].lastMs = nowMs;   // seen for the first time: the count starts here
        } else {
            const int64_t step = nowMs - it->second.lastMs;
            if (step > 0 && step <= kMaxStepMs) {
                int64_t& rem = remainderMs_[key];
                rem += step;
                if (rem >= 1000) {
                    rec.seconds += static_cast<uint64_t>(rem / 1000);
                    rem %= 1000;
                    dirty_ = true;
                }
            }
            it->second.lastMs = nowMs;
        }
        if (isDate(today) && rec.lastPlayed != today) {
            rec.lastPlayed = today;
            dirty_ = true;
        }
    }
    return dirty_ && (stopped || nowMs - lastSaveMs_ >= kSaveEveryMs);
}

void PlayTimes::markSaved(int64_t nowMs)
{
    dirty_ = false;
    lastSaveMs_ = nowMs;
}

// ============================================================================ the file
std::filesystem::path playTimePath(const std::filesystem::path& settingsRoot) { return settingsRoot / L"playtime.ini"; }

bool loadPlayTimes(const std::filesystem::path& file, PlayTimes& out, std::string* err)
{
    out = PlayTimes{};
    std::error_code ec;
    if (!std::filesystem::exists(file, ec)) return true;
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        if (err) *err = "cannot read " + file.filename().string();
        return false;
    }
    std::string line, section;
    while (std::getline(in, line)) {
        std::string t = trim(line);
        if (t.size() >= 3 && static_cast<unsigned char>(t[0]) == 0xEF && static_cast<unsigned char>(t[1]) == 0xBB && static_cast<unsigned char>(t[2]) == 0xBF)
            t = trim(t.substr(3));
        if (t.empty() || t[0] == ';' || t[0] == '#') continue;
        if (t[0] == '[') {
            const size_t close = t.find(']');
            section = trim(t.substr(1, close == std::string::npos ? std::string::npos : close - 1));
            std::transform(section.begin(), section.end(), section.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            continue;
        }
        const size_t eq = t.find('=');
        if (eq == std::string::npos || section != "games") continue;
        const std::string key = trim(t.substr(0, eq));
        std::string value = t.substr(eq + 1);
        if (const size_t sc = value.find(';'); sc != std::string::npos) value.resize(sc);
        if (key.empty() || safeGameId(key) != key) continue;
        // <seconds>, <date>
        const size_t comma = value.find(',');
        const std::string secs = trim(value.substr(0, comma));
        if (secs.empty() || secs.size() > 12 || !std::all_of(secs.begin(), secs.end(), [](unsigned char c) { return c >= '0' && c <= '9'; })) continue;
        PlayRecord r;
        r.seconds = std::stoull(secs);
        if (comma != std::string::npos) r.lastPlayed = trim(value.substr(comma + 1));
        out.set(key, r);
    }
    return true;
}

bool savePlayTimes(const std::filesystem::path& file, const PlayTimes& times, std::string* err)
{
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    std::string text = "; Paradox play time: counted on this PC while Paradox is open and a game runs.\r\n"
                       "; <game> = <seconds>, <date last played>\r\n[games]\r\n";
    for (const auto& [id, r] : times.all()) {
        if (r.seconds == 0 && r.lastPlayed.empty()) continue;
        text += id + " = " + std::to_string(r.seconds) + (r.lastPlayed.empty() ? "" : ", " + r.lastPlayed) + "\r\n";
    }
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

// ============================================================================ words
std::string playTimeText(uint64_t seconds)
{
    if (seconds == 0) return {};
    const uint64_t minutes = seconds / 60;
    if (minutes == 0) return "Less than a minute";
    const uint64_t h = minutes / 60, m = minutes % 60;
    if (h == 0) return std::to_string(m) + " min";
    std::string s = formatUnsigned(h) + " h";
    if (m) s += " " + std::to_string(m) + " min";
    return s;
}

bool dayNumber(const std::string& iso, int64_t& days)
{
    if (iso.size() != 10 || iso[4] != '-' || iso[7] != '-') return false;
    for (size_t i : {0u, 1u, 2u, 3u, 5u, 6u, 8u, 9u})
        if (iso[i] < '0' || iso[i] > '9') return false;
    const int y = (iso[0] - '0') * 1000 + (iso[1] - '0') * 100 + (iso[2] - '0') * 10 + (iso[3] - '0');
    const int m = (iso[5] - '0') * 10 + (iso[6] - '0');
    const int d = (iso[8] - '0') * 10 + (iso[9] - '0');
    if (y < 1970 || m < 1 || m > 12 || d < 1) return false;
    static constexpr int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    if (d > kDays[m - 1] + (m == 2 && leap ? 1 : 0)) return false;
    // Days from the civil date (the usual era arithmetic; March starts the year).
    const int yy = m <= 2 ? y - 1 : y;
    const int era = yy / 400;
    const int yoe = yy - era * 400;
    const int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    days = static_cast<int64_t>(era) * 146097 + doe - 719468;
    return true;
}

std::string lastPlayedText(const std::string& lastPlayed, const std::string& today)
{
    int64_t a = 0, b = 0;
    if (!dayNumber(lastPlayed, a)) return {};
    if (!dayNumber(today, b)) return lastPlayed;
    const int64_t ago = b - a;
    if (ago == 0) return "Today";
    if (ago == 1) return "Yesterday";
    if (ago >= 2 && ago <= 6) return std::to_string(ago) + " days ago";
    return lastPlayed;
}

std::string localDate()
{
    SYSTEMTIME t;
    GetLocalTime(&t);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04u-%02u-%02u", t.wYear, t.wMonth, t.wDay);
    return buf;
}

}  // namespace paradox::app
