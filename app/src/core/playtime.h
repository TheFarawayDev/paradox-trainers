// Paradox app: play time. While Paradox is open and sees a library game running (core/running.h:
// process names only), it counts the time and notes the day. This is Paradox's own count: it is
// not the game's or the store's total, it stays on this PC and is never sent anywhere.
//
// Stored in <settings root>\playtime.ini (UTF-8, written by Paradox):
//   ; Paradox play time ...
//   [games]
//   dirttown = 12000, 2026-12-14     ; seconds counted, and the local date it was last played
//
// The window calls advance() about once a second with the games running now, and writes the file
// when advance() says so: when a game stops, and otherwise at most once a minute. The clock and
// the date are arguments, so the tests run it with made-up ones.
#pragma once
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace paradox::app {

struct PlayRecord {
    uint64_t seconds = 0;        // counted by Paradox
    std::string lastPlayed;      // local date, "2026-12-14"; "" = never seen running
};

class PlayTimes {
public:
    // Two steps further apart than this are not counted (the PC slept, or the clock jumped).
    static constexpr int64_t kMaxStepMs = 5 * 60 * 1000;
    // Time between two writes of the file while a game keeps running.
    static constexpr int64_t kSaveEveryMs = 60 * 1000;

    // What is known about a game; zero and "" when it was never seen running.
    PlayRecord get(const std::string& gameId) const;
    void set(const std::string& gameId, const PlayRecord& r);
    const std::map<std::string, PlayRecord>& all() const { return records_; }

    // One step. 'running' are the ids of the library games running now, 'nowMs' is a clock that
    // only moves forward (milliseconds), 'today' the local date ("2026-12-14"). A game is credited
    // with the time since the step before when it was running at both. Returns true when the file
    // should be written now.
    bool advance(const std::vector<std::string>& running, int64_t nowMs, const std::string& today);
    bool dirty() const { return dirty_; }
    void markSaved(int64_t nowMs);

private:
    struct Session {
        int64_t lastMs = 0;      // the last step this game was seen running at
    };
    std::map<std::string, PlayRecord> records_;   // by safeGameId
    std::map<std::string, int64_t> remainderMs_;  // counted milliseconds below one second
    std::map<std::string, Session> sessions_;
    bool dirty_ = false;
    int64_t lastSaveMs_ = -1;
};

std::filesystem::path playTimePath(const std::filesystem::path& settingsRoot);
// A missing file is not an error (nothing played yet). False with 'err' when it cannot be read.
bool loadPlayTimes(const std::filesystem::path& file, PlayTimes& out, std::string* err = nullptr);
// Writes atomically (temp file + rename), creating the folder.
bool savePlayTimes(const std::filesystem::path& file, const PlayTimes& times, std::string* err = nullptr);

// "3 h 20 min", "3 h", "12 min", "Less than a minute"; "" for nothing counted yet.
std::string playTimeText(uint64_t seconds);
// "Today", "Yesterday", "3 days ago" (up to 6), and from a week on the date itself as it is
// stored ("2026-12-01", for kit's ShortDate). "" when 'lastPlayed' is empty or not a date. A date
// after 'today' (the PC's clock was changed) also comes back as the date.
std::string lastPlayedText(const std::string& lastPlayed, const std::string& today);
// Days from 1970-01-01 to a "YYYY-MM-DD" date; false when the text is not a real date.
bool dayNumber(const std::string& isoDate, int64_t& days);
// Today's date on this PC's clock, "2026-12-14".
std::string localDate();

}  // namespace paradox::app
