// Updates of the app itself. Paradox asks the release list for the newest version, downloads its
// installer into <settings root>\updates, checks it against the size and SHA-256 the release
// list gives, and hands over to it: the installer waits for Paradox to close, replaces the files
// and starts Paradox again.
//
// The check and the download are plain logic over UpdateOps, so the tests drive them with fake
// answers and never go online; Updater runs them on a worker thread and gives the window a status
// to draw. The requests carry nothing about the PC or the user. Trainers come inside the app, so
// they update with it.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace paradox::app {

struct AppVersion {
    int major = 0, minor = 0, patch = 0;
    bool valid = false;
};
// "0.1.12" or "v0.1.12"; three numbers, nothing else.
AppVersion parseVersion(const std::string& text);
int compareVersions(const AppVersion& a, const AppVersion& b);   // <0, 0, >0
std::string versionText(const AppVersion& v);

inline constexpr const char* kLatestReleaseUrl = "https://api.github.com/repos/TheFarawayDev/paradox-trainers/releases/latest";
// An installer is only ever taken from here.
inline constexpr const char* kReleaseDownloadPrefix = "https://github.com/TheFarawayDev/paradox-trainers/releases/download/";
inline constexpr const char* kDownloadPageUrl = "https://thefarawaydev.github.io/paradox-trainers/download.html";
inline constexpr const char* kChangelogUrl = "https://thefarawaydev.github.io/paradox-trainers/changelog.html";
inline constexpr size_t kMaxReleaseListBytes = 1024u * 1024u;
inline constexpr size_t kMaxInstallerBytes = 96u * 1024u * 1024u;

struct ReleaseInfo {
    AppVersion version;
    std::string url;        // the installer
    uint64_t size = 0;
    std::string sha256;     // lowercase hex
};
// Reads the release list's answer for the newest release. False with 'err' when it is not a
// release with an installer that can be checked (version, size and SHA-256 all present).
bool parseLatestRelease(const std::string& json, ReleaseInfo& out, std::string* err = nullptr);

// SHA-256 of a block of bytes or of a file, as lowercase hex; "" when it cannot be worked out.
std::string sha256Hex(const std::string& bytes);
std::string sha256OfFile(const std::filesystem::path& file);

// <settings root>\updates and the installer of a version in it.
std::filesystem::path updatesDir(const std::filesystem::path& settingsRoot);
std::filesystem::path installerPath(const std::filesystem::path& dir, const AppVersion& v);

enum class UpdateStep : uint8_t { Idle, Checking, UpToDate, Available, Downloading, Ready, Failed };

struct UpdateStatus {
    UpdateStep step = UpdateStep::Idle;
    AppVersion latest;                 // Available, Downloading, Ready
    uint64_t got = 0, total = 0;       // Downloading
    std::filesystem::path installer;   // Ready
    std::string message;               // Failed: one line for the user
};

struct UpdateOps {
    // GET over https: the body into 'bytes', at most 'maxBytes'. 'progress' (may be empty) gets
    // the bytes so far and the total when known; returning false stops the download.
    std::function<bool(const std::string& url, std::string& bytes, size_t maxBytes, const std::function<bool(uint64_t got, uint64_t total)>& progress)> get;
};

// One check, to the end: UpToDate, Available (a newer version, not downloaded because 'download'
// is false), Ready (downloaded and checked) or Failed. 'progress' is called for every step.
UpdateStatus runUpdate(const AppVersion& current, const std::filesystem::path& dir, const UpdateOps& ops, bool download,
                       const std::function<void(const UpdateStatus&)>& progress = {}, const std::atomic<bool>* cancel = nullptr);

// An installer of a newer version that an earlier run downloaded and checked (its SHA-256 is
// kept next to it and checked again). Installers of this version or older are removed.
struct PendingUpdate {
    AppVersion version;
    std::filesystem::path installer;
};
std::optional<PendingUpdate> pendingUpdate(const std::filesystem::path& dir, const AppVersion& current);

// The version Paradox last handed to its installer by itself, so a failed update is not tried
// again at every start. Cleared once this version is that one or newer.
AppVersion attemptedUpdate(const std::filesystem::path& dir, const AppVersion& current);
void markAttempted(const std::filesystem::path& dir, const AppVersion& v);

// One check at a time, on a worker thread.
class Updater {
public:
    Updater() = default;
    ~Updater();
    Updater(const Updater&) = delete;
    Updater& operator=(const Updater&) = delete;

    void start(const AppVersion& current, const std::filesystem::path& dir, UpdateOps ops, bool download);   // ignored while busy
    bool busy() const { return busy_.load(); }
    void cancel();
    UpdateStatus status() const;
    void set(const UpdateStatus& s);   // not while busy: the status to show (a pending update, the harness)

private:
    mutable std::mutex mutex_;
    UpdateStatus status_;
    std::thread worker_;
    std::atomic<bool> busy_{false}, cancel_{false};
};

}  // namespace paradox::app
