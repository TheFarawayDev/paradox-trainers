// Game covers Paradox fetches itself: where they are kept, what is accepted as an image, and the
// worker that writes them. The download function here is a fake; no test goes online.
#include <atomic>
#include <filesystem>
#include <string>

#include "core/covers.h"
#include "core/detect.h"
#include "core/library.h"
#include "test_framework.h"

using namespace paradox;
using namespace paradox::app;
namespace fs = std::filesystem;

namespace {
const std::string kJpeg = std::string("\xFF\xD8\xFF\xE0", 4) + "not really a picture";
}

TEST(covers_url_and_path)
{
    CHECK_EQ(steamCoverUrl(2093410), std::string("https://cdn.cloudflare.steamstatic.com/steam/apps/2093410/library_600x900.jpg"));
    CHECK(coverCachePath(fs::path("S"), 42) == fs::path("S") / "covers" / "steam-42.jpg");
}

TEST(covers_accepts_only_images)
{
    CHECK(looksLikeImage(kJpeg));
    CHECK(looksLikeImage(std::string("\x89PNG\r\n\x1a\n", 8) + "IHDR"));
    CHECK(!looksLikeImage(""));
    CHECK(!looksLikeImage("<html><body>404</body></html>"));
    CHECK(!looksLikeImage(std::string("\xFF\xD8", 2)));
}

TEST(covers_fetcher_writes_the_file_once)
{
    const fs::path root = test::workDir() / "covers" / "ok";
    std::error_code ec;
    fs::remove_all(root, ec);
    std::atomic<int> calls{0};
    std::string asked;
    CoverFetcher::Download dl = [&](const std::string& url, std::string& bytes) {
        ++calls;
        asked = url;
        bytes = kJpeg;
        return true;
    };
    CoverFetcher f;
    f.request(dl, root, 2093410);
    f.request(dl, root, 2093410);   // already asked for
    f.wait();
    CHECK_EQ(calls.load(), 1);
    CHECK_EQ(asked, steamCoverUrl(2093410));
    const std::vector<int64_t> done = f.takeFinished();
    REQUIRE(done.size() == 1);
    CHECK(done[0] == 2093410);
    CHECK(f.takeFinished().empty());
    const fs::path file = coverCachePath(root, 2093410);
    REQUIRE(fs::is_regular_file(file));
    CHECK_EQ(static_cast<size_t>(fs::file_size(file)), kJpeg.size());
    CHECK(!fs::exists(fs::path(file).concat(".part")));
    // A second fetcher finds the file and does not ask again.
    CoverFetcher g;
    g.request(dl, root, 2093410);
    g.wait();
    CHECK_EQ(calls.load(), 1);
}

TEST(covers_fetcher_keeps_nothing_that_is_not_an_image)
{
    const fs::path root = test::workDir() / "covers" / "bad";
    std::error_code ec;
    fs::remove_all(root, ec);
    CoverFetcher f;
    f.request([](const std::string&, std::string& bytes) { bytes = "<html>not found</html>"; return true; }, root, 1);
    f.request([](const std::string&, std::string& bytes) { bytes.assign(kMaxCoverBytes + 1, 'x'); bytes.replace(0, 3, "\xFF\xD8\xFF"); return true; }, root, 2);
    f.request([](const std::string&, std::string&) { return false; }, root, 3);
    f.request({}, root, 4);            // no download function: nothing happens
    f.request([](const std::string&, std::string& bytes) { bytes = "x"; return true; }, root, 0);   // not an app id
    f.wait();
    CHECK(f.takeFinished().empty());
    for (int64_t app : {1, 2, 3, 4}) CHECK(!fs::exists(coverCachePath(root, app)));
}

TEST(covers_steam_cache_new_file_names)
{
    const fs::path steam = test::workDir() / "covers" / "steam";
    std::error_code ec;
    fs::remove_all(steam, ec);
    const fs::path dir = steam / "appcache" / "librarycache" / "77";
    fs::create_directories(dir / "abc123");
    CHECK(steamCover(steam, 77).empty());
    test::writeText(dir / "abc123" / "library_capsule.jpg", kJpeg);
    CHECK(steamCover(steam, 77) == dir / "abc123" / "library_capsule.jpg");
    test::writeText(dir / "library_600x900.jpg", kJpeg);
    CHECK(steamCover(steam, 77) == dir / "library_600x900.jpg");
}
