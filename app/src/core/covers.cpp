#include "core/covers.h"

#include <fstream>
#include <system_error>

namespace paradox::app {

std::string steamCoverUrl(int64_t steamApp)
{
    return "https://cdn.cloudflare.steamstatic.com/steam/apps/" + std::to_string(steamApp) + "/library_600x900.jpg";
}

std::filesystem::path coverCachePath(const std::filesystem::path& settingsRoot, int64_t steamApp)
{
    return settingsRoot / L"covers" / (L"steam-" + std::to_wstring(steamApp) + L".jpg");
}

bool looksLikeImage(const std::string& bytes)
{
    const auto at = [&](size_t i) { return static_cast<unsigned char>(bytes[i]); };
    if (bytes.size() >= 3 && at(0) == 0xFF && at(1) == 0xD8 && at(2) == 0xFF) return true;
    return bytes.size() >= 8 && bytes.compare(0, 8, "\x89PNG\r\n\x1a\n", 8) == 0;
}

CoverFetcher::~CoverFetcher()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.clear();
    }
    if (worker_.joinable()) worker_.join();
}

void CoverFetcher::request(const Download& download, const std::filesystem::path& settingsRoot, int64_t steamApp)
{
    if (!download || steamApp <= 0 || settingsRoot.empty()) return;
    const std::filesystem::path file = coverCachePath(settingsRoot, steamApp);
    std::error_code ec;
    if (std::filesystem::is_regular_file(file, ec)) return;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!asked_.insert(steamApp).second) return;
    queue_.push_back({download, file, steamApp});
    if (!running_) {
        if (worker_.joinable()) worker_.join();
        running_ = true;
        worker_ = std::thread([this] { run(); });
    }
}

void CoverFetcher::run()
{
    for (;;) {
        Job job;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (queue_.empty()) {
                running_ = false;
                return;
            }
            job = queue_.front();
            queue_.erase(queue_.begin());
        }
        std::string bytes;
        if (!job.download(steamCoverUrl(job.app), bytes) || bytes.size() > kMaxCoverBytes || !looksLikeImage(bytes)) continue;
        std::error_code ec;
        std::filesystem::create_directories(job.file.parent_path(), ec);
        // Written under another name first, so a half-written file is never taken for a cover.
        std::filesystem::path tmp = job.file;
        tmp += L".part";
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            if (!out) {
                out.close();
                std::filesystem::remove(tmp, ec);
                continue;
            }
        }
        std::filesystem::rename(tmp, job.file, ec);
        if (ec) {
            std::filesystem::remove(tmp, ec);
            continue;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        finished_.push_back(job.app);
    }
}

std::vector<int64_t> CoverFetcher::takeFinished()
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<int64_t> out;
    out.swap(finished_);
    return out;
}

void CoverFetcher::wait()
{
    if (worker_.joinable()) worker_.join();
}

}  // namespace paradox::app
