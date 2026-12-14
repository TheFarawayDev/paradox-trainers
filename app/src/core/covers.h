// Cover art for games whose art is not in the store client's own cache.
//
// Steam keeps a game's cover in its library cache only after the client has shown it. When that
// file is missing, Paradox can fetch the same picture from Steam's public image server once and
// keep it in <settings root>\covers. The request carries the Steam app id and nothing else. The
// setting download_covers turns this off; the render harness and the tests never go online (they
// pass their own download function, or none).
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace paradox::app {

inline constexpr size_t kMaxCoverBytes = 4u * 1024u * 1024u;

// https://cdn.cloudflare.steamstatic.com/steam/apps/<app>/library_600x900.jpg
std::string steamCoverUrl(int64_t steamApp);
// <settings root>\covers\steam-<app>.jpg
std::filesystem::path coverCachePath(const std::filesystem::path& settingsRoot, int64_t steamApp);
// True for the start of a JPEG or PNG file. Anything else (an error page, say) is not kept.
bool looksLikeImage(const std::string& bytes);

// Fetches covers on one worker thread, one at a time. A cover is asked for at most once per run.
class CoverFetcher {
public:
    // Fills 'bytes' with the body of 'url' (at most kMaxCoverBytes); false when it fails.
    using Download = std::function<bool(const std::string& url, std::string& bytes)>;

    CoverFetcher() = default;
    ~CoverFetcher();
    CoverFetcher(const CoverFetcher&) = delete;
    CoverFetcher& operator=(const CoverFetcher&) = delete;

    // Queues the cover of a Steam app. Does nothing without a download function, for an app that
    // was already asked for, or when its file exists.
    void request(const Download& download, const std::filesystem::path& settingsRoot, int64_t steamApp);
    // The apps whose cover file was written since the last call.
    std::vector<int64_t> takeFinished();
    // Waits for the queue to empty (tests, and before the window closes).
    void wait();

private:
    void run();

    std::mutex mutex_;
    std::thread worker_;
    bool running_ = false;
    struct Job {
        Download download;
        std::filesystem::path file;
        int64_t app = 0;
    };
    std::vector<Job> queue_;
    std::set<int64_t> asked_;
    std::vector<int64_t> finished_;
};

}  // namespace paradox::app
