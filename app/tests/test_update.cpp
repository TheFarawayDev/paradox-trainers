// Updates of the app: version numbers, reading the release list, and the check-download-verify
// sequence. Every answer here is a fake; no test goes online.
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "core/args.h"
#include "core/library.h"
#include "core/update.h"
#include "test_framework.h"

using namespace paradox;
using namespace paradox::app;
namespace fs = std::filesystem;

namespace {

const std::string kInstaller = "MZ this stands in for the installer's bytes";

std::string releaseJson(const std::string& tag, const std::string& fileName, const std::string& bytes, bool digest = true, const std::string& notes = "")
{
    std::string s = "{\"tag_name\": \"" + tag + "\", \"draft\": false, \"prerelease\": false, \"body\": \"" + notes + "\", \"assets\": [";
    s += "{\"name\": \"SupremeRuler2030-Trainer.zip\", \"size\": 10, \"browser_download_url\": \"" + std::string(kReleaseDownloadPrefix) + tag + "/SupremeRuler2030-Trainer.zip\"},";
    s += "{\"name\": \"" + fileName + "\", \"size\": " + std::to_string(bytes.size()) + ", \"browser_download_url\": \"" + std::string(kReleaseDownloadPrefix) + tag + "/" + fileName + "\"";
    if (digest) s += ", \"digest\": \"sha256:" + sha256Hex(bytes) + "\"";
    s += "}]}";
    return s;
}

fs::path freshDir(const char* name)
{
    const fs::path dir = test::workDir() / "update" / name;
    std::error_code ec;
    fs::remove_all(dir, ec);
    return dir;
}

// The release list answers with 'list'; the installer's address with 'file'.
UpdateOps fakeOps(const std::string& list, const std::string& file, std::vector<std::string>* asked = nullptr, bool fileOk = true)
{
    UpdateOps ops;
    ops.get = [=](const std::string& url, std::string& bytes, size_t maxBytes, const std::function<bool(uint64_t, uint64_t)>& progress) {
        if (asked) asked->push_back(url);
        if (url == kLatestReleaseUrl) {
            bytes = list;
            return !list.empty();
        }
        if (!fileOk) return false;
        bytes = file;
        if (bytes.size() > maxBytes) return false;
        if (progress && !progress(bytes.size(), bytes.size())) return false;
        return true;
    };
    return ops;
}

}  // namespace

TEST(update_versions)
{
    CHECK(parseVersion("0.1.12").valid);
    CHECK_EQ(parseVersion("v2.10.3").minor, 10);
    CHECK_EQ(versionText(parseVersion("v0.1.12")), std::string("0.1.12"));
    CHECK(!parseVersion("").valid);
    CHECK(!parseVersion("1.2").valid);
    CHECK(!parseVersion("1.2.3.4").valid);
    CHECK(!parseVersion("1.2.x").valid);
    CHECK(!parseVersion("1.2.3-beta").valid);
    CHECK(!parseVersion("1.2.99999999").valid);
    CHECK(compareVersions(parseVersion("0.1.9"), parseVersion("0.1.10")) < 0);   // numbers, not text
    CHECK(compareVersions(parseVersion("1.0.0"), parseVersion("0.9.9")) > 0);
    CHECK(compareVersions(parseVersion("0.2.0"), parseVersion("v0.2.0")) == 0);
}

TEST(update_sha256)
{
    CHECK_EQ(sha256Hex(""), std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    CHECK_EQ(sha256Hex("abc"), std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    const fs::path dir = freshDir("sha");
    fs::create_directories(dir);
    {
        std::ofstream out(dir / "f.bin", std::ios::binary);
        out << "abc";
    }
    CHECK_EQ(sha256OfFile(dir / "f.bin"), sha256Hex("abc"));
    CHECK_EQ(sha256OfFile(dir / "missing.bin"), std::string());
}

TEST(update_reads_the_release_list)
{
    ReleaseInfo info;
    std::string err;
    CHECK(parseLatestRelease(releaseJson("v0.1.7", "Paradox-Setup.exe", kInstaller), info, &err));
    CHECK_EQ(versionText(info.version), std::string("0.1.7"));
    CHECK_EQ(info.url, std::string(kReleaseDownloadPrefix) + "v0.1.7/Paradox-Setup.exe");
    CHECK_EQ(info.size, static_cast<uint64_t>(kInstaller.size()));
    CHECK_EQ(info.sha256, sha256Hex(kInstaller));

    // Without a digest field the SHA-256 written in the notes is used.
    const std::string notes = "What changed:\\n\\nSHA-256:\\n\\n    " + sha256Hex(kInstaller) + "  Paradox-Setup.exe\\n";
    ReleaseInfo fromNotes;
    CHECK(parseLatestRelease(releaseJson("v0.1.7", "Paradox-Setup.exe", kInstaller, false, notes), fromNotes, &err));
    CHECK_EQ(fromNotes.sha256, sha256Hex(kInstaller));

    // Nothing to check the installer with: not used.
    ReleaseInfo none;
    CHECK(!parseLatestRelease(releaseJson("v0.1.7", "Paradox-Setup.exe", kInstaller, false), none, &err));
    CHECK(!parseLatestRelease("not json", none, &err));
    CHECK(!parseLatestRelease("{\"tag_name\": \"nightly\", \"assets\": []}", none, &err));
    CHECK(!parseLatestRelease(releaseJson("v0.1.7", "notes.txt", kInstaller), none, &err));   // no installer among the files
    // An installer anywhere but Paradox's own releases is not taken.
    std::string elsewhere = releaseJson("v0.1.7", "Paradox-Setup.exe", kInstaller);
    const std::string from = std::string(kReleaseDownloadPrefix) + "v0.1.7/Paradox-Setup.exe";
    elsewhere.replace(elsewhere.find(from), from.size(), "https://example.com/Paradox-Setup.exe");
    CHECK(!parseLatestRelease(elsewhere, none, &err));
    // A release that is not final.
    std::string pre = releaseJson("v0.1.7", "Paradox-Setup.exe", kInstaller);
    pre.replace(pre.find("\"prerelease\": false"), 19, "\"prerelease\": true");
    CHECK(!parseLatestRelease(pre, none, &err));
}

TEST(update_up_to_date_asks_once_and_downloads_nothing)
{
    const fs::path dir = freshDir("current");
    std::vector<std::string> asked;
    const UpdateStatus s = runUpdate(parseVersion("0.1.7"), dir, fakeOps(releaseJson("v0.1.7", "Paradox-Setup.exe", kInstaller), kInstaller, &asked), true);
    CHECK(s.step == UpdateStep::UpToDate);
    CHECK_EQ(asked.size(), static_cast<size_t>(1));
    // An older release on the list is not a downgrade.
    CHECK(runUpdate(parseVersion("0.2.0"), dir, fakeOps(releaseJson("v0.1.7", "Paradox-Setup.exe", kInstaller), kInstaller), true).step == UpdateStep::UpToDate);
}

TEST(update_downloads_checks_and_keeps_the_installer)
{
    const fs::path dir = freshDir("ready");
    std::vector<UpdateStep> steps;
    std::vector<std::string> asked;
    const UpdateStatus s = runUpdate(parseVersion("0.1.7"), dir, fakeOps(releaseJson("v0.1.9", "Paradox-Setup.exe", kInstaller), kInstaller, &asked), true,
                                     [&](const UpdateStatus& st) { steps.push_back(st.step); });
    CHECK(s.step == UpdateStep::Ready);
    CHECK_EQ(versionText(s.latest), std::string("0.1.9"));
    CHECK(s.installer == installerPath(dir, parseVersion("0.1.9")));
    CHECK_EQ(sha256OfFile(s.installer), sha256Hex(kInstaller));
    CHECK(!steps.empty() && steps.front() == UpdateStep::Checking && steps.back() == UpdateStep::Ready);
    CHECK_EQ(asked.size(), static_cast<size_t>(2));

    // The next run finds it: the list is asked, the file is not downloaded again.
    asked.clear();
    CHECK(runUpdate(parseVersion("0.1.7"), dir, fakeOps(releaseJson("v0.1.9", "Paradox-Setup.exe", kInstaller), kInstaller, &asked), true).step == UpdateStep::Ready);
    CHECK_EQ(asked.size(), static_cast<size_t>(1));
    // And a start without the network finds it too.
    const std::optional<PendingUpdate> p = pendingUpdate(dir, parseVersion("0.1.7"));
    CHECK(p.has_value());
    if (p) CHECK_EQ(versionText(p->version), std::string("0.1.9"));
    // Once that version runs, its installer is cleared away.
    CHECK(!pendingUpdate(dir, parseVersion("0.1.9")).has_value());
    std::error_code ec;
    CHECK(!fs::exists(installerPath(dir, parseVersion("0.1.9")), ec));
}

TEST(update_keeps_nothing_that_does_not_match)
{
    const fs::path dir = freshDir("damaged");
    // The bytes that arrive are not the ones the list describes.
    const UpdateStatus s = runUpdate(parseVersion("0.1.7"), dir, fakeOps(releaseJson("v0.1.9", "Paradox-Setup.exe", kInstaller), "MZ something else of another length"), true);
    CHECK(s.step == UpdateStep::Failed);
    std::error_code ec;
    CHECK(!fs::exists(installerPath(dir, parseVersion("0.1.9")), ec));
    CHECK(!pendingUpdate(dir, parseVersion("0.1.7")).has_value());
    // Same length, other bytes.
    std::string flipped = kInstaller;
    flipped[5] ^= 1;
    CHECK(runUpdate(parseVersion("0.1.7"), dir, fakeOps(releaseJson("v0.1.9", "Paradox-Setup.exe", kInstaller), flipped), true).step == UpdateStep::Failed);
    // The download fails, or the list cannot be reached.
    CHECK(runUpdate(parseVersion("0.1.7"), dir, fakeOps(releaseJson("v0.1.9", "Paradox-Setup.exe", kInstaller), kInstaller, nullptr, false), true).step == UpdateStep::Failed);
    CHECK(runUpdate(parseVersion("0.1.7"), dir, fakeOps("", kInstaller), true).step == UpdateStep::Failed);
    // A file someone changed after it was checked is not offered at the next start.
    CHECK(runUpdate(parseVersion("0.1.7"), dir, fakeOps(releaseJson("v0.1.9", "Paradox-Setup.exe", kInstaller), kInstaller), true).step == UpdateStep::Ready);
    {
        std::ofstream out(installerPath(dir, parseVersion("0.1.9")), std::ios::binary | std::ios::trunc);
        out << "MZ changed on disk";
    }
    CHECK(!pendingUpdate(dir, parseVersion("0.1.7")).has_value());
}

TEST(update_without_download_only_reports)
{
    const fs::path dir = freshDir("available");
    std::vector<std::string> asked;
    const UpdateStatus s = runUpdate(parseVersion("0.1.7"), dir, fakeOps(releaseJson("v0.1.9", "Paradox-Setup.exe", kInstaller), kInstaller, &asked), false);
    CHECK(s.step == UpdateStep::Available);
    CHECK_EQ(versionText(s.latest), std::string("0.1.9"));
    CHECK_EQ(asked.size(), static_cast<size_t>(1));
    std::error_code ec;
    CHECK(!fs::exists(installerPath(dir, parseVersion("0.1.9")), ec));
}

TEST(update_cancel_stops_the_download)
{
    const fs::path dir = freshDir("cancel");
    std::atomic<bool> cancel{false};
    UpdateOps ops = fakeOps(releaseJson("v0.1.9", "Paradox-Setup.exe", kInstaller), kInstaller);
    const auto inner = ops.get;
    ops.get = [&, inner](const std::string& url, std::string& bytes, size_t maxBytes, const std::function<bool(uint64_t, uint64_t)>& progress) {
        if (url != kLatestReleaseUrl) cancel = true;   // the user closes Paradox mid-download
        return inner(url, bytes, maxBytes, progress);
    };
    const UpdateStatus s = runUpdate(parseVersion("0.1.7"), dir, ops, true, {}, &cancel);
    CHECK(s.step == UpdateStep::Idle);
    std::error_code ec;
    CHECK(!fs::exists(installerPath(dir, parseVersion("0.1.9")), ec));
}

TEST(update_attempt_is_remembered_until_it_took)
{
    const fs::path dir = freshDir("attempt");
    CHECK(!attemptedUpdate(dir, parseVersion("0.1.7")).valid);
    markAttempted(dir, parseVersion("0.1.9"));
    CHECK_EQ(versionText(attemptedUpdate(dir, parseVersion("0.1.7"))), std::string("0.1.9"));   // still the old version: it did not take
    CHECK(!attemptedUpdate(dir, parseVersion("0.1.9")).valid);                                  // it took: forgotten
    CHECK(!attemptedUpdate(dir, parseVersion("0.1.7")).valid);
}

TEST(update_worker_reaches_ready)
{
    const fs::path dir = freshDir("worker");
    Updater u;
    u.start(parseVersion("0.1.7"), dir, fakeOps(releaseJson("v0.1.9", "Paradox-Setup.exe", kInstaller), kInstaller), true);
    for (int i = 0; i < 400 && u.busy(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(!u.busy());
    CHECK(u.status().step == UpdateStep::Ready);
}

TEST(update_setting_round_trip)
{
    const fs::path dir = freshDir("setting");
    fs::create_directories(dir);
    AppSettings s;
    CHECK(s.autoUpdate);   // on unless the user turns it off
    s.autoUpdate = false;
    CHECK(saveAppSettings(appSettingsPath(dir), s));
    AppSettings back;
    CHECK(loadAppSettings(appSettingsPath(dir), back));
    CHECK(!back.autoUpdate);
}

TEST(update_options)
{
    const AppArgs a = parseArgs({L"--no-update", L"--update-state", L"ready"});
    CHECK_EQ(a.error, std::string());
    CHECK(a.noUpdate);
    CHECK_EQ(a.updateState, std::string("ready"));
    CHECK(!a.checkUpdate);
    CHECK(parseArgs({L"--check-update"}).checkUpdate);
    CHECK(parseArgs({L"--updated"}).updated);
    CHECK(!a.updated);
    CHECK(!parseArgs({L"--update-state", L"sideways"}).error.empty());
}
