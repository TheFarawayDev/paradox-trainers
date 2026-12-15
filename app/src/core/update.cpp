#include "core/update.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <system_error>
#include <vector>

#include <windows.h>
#include <bcrypt.h>

#include "paradox/json.h"

namespace paradox::app {

namespace fs = std::filesystem;

namespace {

constexpr wchar_t kInstallerPrefix[] = L"Paradox-Setup-";
constexpr wchar_t kAttemptedName[] = L"attempted.txt";

std::string lower(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool isHex64(const std::string& s)
{
    return s.size() == 64 && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
}

bool endsWith(const std::string& s, const std::string& tail)
{
    return s.size() >= tail.size() && s.compare(s.size() - tail.size(), tail.size(), tail) == 0;
}

// The installer among a release's files: "Paradox-Setup.exe", or any "...setup....exe".
bool isInstallerName(const std::string& name)
{
    const std::string n = lower(name);
    return endsWith(n, ".exe") && n.find("setup") != std::string::npos;
}

// A SHA-256 written in the release's notes as "<64 hex>  <file name>".
std::string hashFromNotes(const std::string& notes, const std::string& fileName)
{
    size_t start = 0;
    while (start < notes.size()) {
        size_t end = notes.find('\n', start);
        if (end == std::string::npos) end = notes.size();
        const std::string line = notes.substr(start, end - start);
        start = end + 1;
        if (line.find(fileName) == std::string::npos) continue;
        for (size_t i = 0; i + 64 <= line.size(); ++i) {
            const std::string h = line.substr(i, 64);
            const bool boundedLeft = i == 0 || !std::isxdigit(static_cast<unsigned char>(line[i - 1]));
            const bool boundedRight = i + 64 == line.size() || !std::isxdigit(static_cast<unsigned char>(line[i + 64]));
            if (boundedLeft && boundedRight && isHex64(h)) return lower(h);
        }
    }
    return {};
}

std::string readSmallFile(const fs::path& file, size_t max = 4096)
{
    std::ifstream in(file, std::ios::binary);
    if (!in) return {};
    std::string text(max, '\0');
    in.read(text.data(), static_cast<std::streamsize>(max));
    text.resize(static_cast<size_t>(in.gcount()));
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.pop_back();
    return text;
}

bool writeFile(const fs::path& file, const std::string& bytes)
{
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.flush();
    return static_cast<bool>(out);
}

fs::path hashPath(fs::path installer)
{
    installer += L".sha256";
    return installer;
}

// "Paradox-Setup-0.1.12.exe" -> 0.1.12.
AppVersion versionOfInstaller(const fs::path& file)
{
    const std::wstring name = file.filename().wstring();
    const size_t pre = std::size(kInstallerPrefix) - 1;
    if (name.size() <= pre + 4 || name.compare(0, pre, kInstallerPrefix) != 0 || name.compare(name.size() - 4, 4, L".exe") != 0) return {};
    std::string v;
    for (size_t i = pre; i < name.size() - 4; ++i) v.push_back(name[i] < 128 ? static_cast<char>(name[i]) : '?');
    return parseVersion(v);
}

class Sha256 {
public:
    Sha256()
    {
        if (BCryptOpenAlgorithmProvider(&alg_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) alg_ = nullptr;
        if (alg_ && BCryptCreateHash(alg_, &hash_, nullptr, 0, nullptr, 0, 0) != 0) hash_ = nullptr;
    }
    ~Sha256()
    {
        if (hash_) BCryptDestroyHash(hash_);
        if (alg_) BCryptCloseAlgorithmProvider(alg_, 0);
    }
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;
    bool add(const char* data, size_t n)
    {
        while (hash_ && n > 0) {
            const ULONG part = static_cast<ULONG>(std::min<size_t>(n, 1u << 30));
            if (BCryptHashData(hash_, reinterpret_cast<PUCHAR>(const_cast<char*>(data)), part, 0) != 0) return false;
            data += part;
            n -= part;
        }
        return hash_ != nullptr;
    }
    std::string hex()
    {
        unsigned char digest[32] = {};
        if (!hash_ || BCryptFinishHash(hash_, digest, sizeof(digest), 0) != 0) return {};
        static const char kDigits[] = "0123456789abcdef";
        std::string out;
        for (unsigned char b : digest) {
            out.push_back(kDigits[b >> 4]);
            out.push_back(kDigits[b & 15]);
        }
        return out;
    }

private:
    BCRYPT_ALG_HANDLE alg_ = nullptr;
    BCRYPT_HASH_HANDLE hash_ = nullptr;
};

UpdateStatus failed(const std::string& message)
{
    UpdateStatus s;
    s.step = UpdateStep::Failed;
    s.message = message;
    return s;
}

// Removes installers (and their side files) that are not newer than this version, and files a
// stopped download left behind.
void removeOld(const fs::path& dir, const AppVersion& current)
{
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path p = it->path();
        const std::wstring ext = p.extension().wstring();
        fs::path installer = p;
        if (ext == L".part") {
            std::error_code rm;
            fs::remove(p, rm);
            continue;
        }
        if (ext == L".sha256") installer.replace_extension();
        const AppVersion v = versionOfInstaller(installer);
        if (!v.valid || compareVersions(v, current) > 0) continue;
        std::error_code rm;
        fs::remove(p, rm);
    }
}

}  // namespace

AppVersion parseVersion(const std::string& text)
{
    AppVersion v;
    size_t i = !text.empty() && (text[0] == 'v' || text[0] == 'V') ? 1 : 0;
    int parts[3] = {0, 0, 0};
    for (int p = 0; p < 3; ++p) {
        if (i >= text.size() || !std::isdigit(static_cast<unsigned char>(text[i]))) return {};
        int n = 0, digits = 0;
        while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) {
            if (++digits > 7) return {};
            n = n * 10 + (text[i] - '0');
            ++i;
        }
        parts[p] = n;
        if (p < 2) {
            if (i >= text.size() || text[i] != '.') return {};
            ++i;
        }
    }
    if (i != text.size()) return {};
    v.major = parts[0];
    v.minor = parts[1];
    v.patch = parts[2];
    v.valid = true;
    return v;
}

int compareVersions(const AppVersion& a, const AppVersion& b)
{
    if (a.major != b.major) return a.major < b.major ? -1 : 1;
    if (a.minor != b.minor) return a.minor < b.minor ? -1 : 1;
    if (a.patch != b.patch) return a.patch < b.patch ? -1 : 1;
    return 0;
}

std::string versionText(const AppVersion& v)
{
    return std::to_string(v.major) + "." + std::to_string(v.minor) + "." + std::to_string(v.patch);
}

bool parseLatestRelease(const std::string& text, ReleaseInfo& out, std::string* err)
{
    const auto fail = [&](const char* why) {
        if (err) *err = why;
        return false;
    };
    json::Value doc;
    json::Error jerr;
    if (!json::parse(text, doc, jerr) || !doc.isObject()) return fail("the release list could not be read");
    const json::Value* tag = doc.find("tag_name");
    const AppVersion v = tag && tag->isString() ? parseVersion(tag->asString()) : AppVersion{};
    if (!v.valid) return fail("the newest release has no version number");
    const json::Value* draft = doc.find("draft");
    const json::Value* pre = doc.find("prerelease");
    if ((draft && draft->isBool() && draft->asBool()) || (pre && pre->isBool() && pre->asBool())) return fail("the newest release is not final");
    const json::Value* assets = doc.find("assets");
    if (!assets || !assets->isArray()) return fail("the newest release has no files");
    const json::Value* body = doc.find("body");
    const std::string notes = body && body->isString() ? body->asString() : std::string();
    for (const json::Value& a : assets->items()) {
        if (!a.isObject()) continue;
        const json::Value* name = a.find("name");
        const json::Value* url = a.find("browser_download_url");
        const json::Value* size = a.find("size");
        if (!name || !name->isString() || !isInstallerName(name->asString())) continue;
        if (!url || !url->isString() || url->asString().rfind(kReleaseDownloadPrefix, 0) != 0) continue;
        if (!size || !size->isNumber() || size->numKind() != json::NumKind::Int || size->asInt64() <= 0) continue;
        if (static_cast<uint64_t>(size->asInt64()) > kMaxInstallerBytes) return fail("the installer is larger than Paradox accepts");
        std::string hash;
        if (const json::Value* digest = a.find("digest"); digest && digest->isString() && digest->asString().rfind("sha256:", 0) == 0)
            hash = lower(digest->asString().substr(7));
        if (!isHex64(hash)) hash = hashFromNotes(notes, name->asString());
        if (!isHex64(hash)) return fail("the release does not say how to check its installer");
        out.version = v;
        out.url = url->asString();
        out.size = static_cast<uint64_t>(size->asInt64());
        out.sha256 = hash;
        return true;
    }
    return fail("the newest release has no installer");
}

std::string sha256Hex(const std::string& bytes)
{
    Sha256 h;
    if (!h.add(bytes.data(), bytes.size())) return {};
    return h.hex();
}

std::string sha256OfFile(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    if (!in) return {};
    Sha256 h;
    std::vector<char> buf(1 << 16);
    for (;;) {
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const std::streamsize got = in.gcount();
        if (got > 0 && !h.add(buf.data(), static_cast<size_t>(got))) return {};
        if (!in) break;
    }
    if (in.bad()) return {};
    return h.hex();
}

fs::path updatesDir(const fs::path& settingsRoot)
{
    return settingsRoot / L"updates";
}

fs::path installerPath(const fs::path& dir, const AppVersion& v)
{
    const std::string name = versionText(v);
    return dir / (std::wstring(kInstallerPrefix) + std::wstring(name.begin(), name.end()) + L".exe");
}

UpdateStatus runUpdate(const AppVersion& current, const fs::path& dir, const UpdateOps& ops, bool download,
                       const std::function<void(const UpdateStatus&)>& progress, const std::atomic<bool>* cancel)
{
    const auto tell = [&](const UpdateStatus& s) {
        if (progress) progress(s);
        return s;
    };
    const auto stopped = [&] { return cancel && cancel->load(); };
    if (!ops.get || !current.valid) return tell(failed("Paradox cannot check for updates in this copy"));

    UpdateStatus s;
    s.step = UpdateStep::Checking;
    tell(s);
    std::string list;
    if (!ops.get(kLatestReleaseUrl, list, kMaxReleaseListBytes, {})) return tell(failed("Could not reach the update server. Check your internet connection"));
    ReleaseInfo info;
    std::string why;
    if (!parseLatestRelease(list, info, &why)) return tell(failed("The update list could not be used: " + why));
    if (compareVersions(info.version, current) <= 0) {
        removeOld(dir, current);
        s.step = UpdateStep::UpToDate;
        return tell(s);
    }
    s.latest = info.version;
    const fs::path file = installerPath(dir, info.version);
    std::error_code ec;
    // Already here from an earlier run?
    if (fs::is_regular_file(file, ec) && fs::file_size(file, ec) == info.size && sha256OfFile(file) == info.sha256) {
        writeFile(hashPath(file), info.sha256);
        s.step = UpdateStep::Ready;
        s.installer = file;
        return tell(s);
    }
    if (!download) {
        s.step = UpdateStep::Available;
        return tell(s);
    }
    if (stopped()) return tell(UpdateStatus{});

    s.step = UpdateStep::Downloading;
    s.total = info.size;
    tell(s);
    std::string bytes;
    const bool got = ops.get(info.url, bytes, kMaxInstallerBytes, [&](uint64_t have, uint64_t) {
        s.got = std::min<uint64_t>(have, info.size);
        tell(s);
        return !stopped();
    });
    if (stopped()) return tell(UpdateStatus{});
    if (!got) return tell(failed("The download did not finish. Check your internet connection"));
    if (bytes.size() != info.size || sha256Hex(bytes) != info.sha256) return tell(failed("The download was damaged on the way, so it was not kept"));

    fs::create_directories(dir, ec);
    removeOld(dir, info.version);   // older installers, this one's leftovers
    fs::path part = file;
    part += L".part";
    if (!writeFile(part, bytes)) {
        fs::remove(part, ec);
        return tell(failed("The update could not be saved. Check the free space on your disk"));
    }
    fs::rename(part, file, ec);
    if (ec) {
        fs::remove(part, ec);
        return tell(failed("The update could not be saved"));
    }
    writeFile(hashPath(file), info.sha256);
    s.step = UpdateStep::Ready;
    s.got = s.total;
    s.installer = file;
    return tell(s);
}

std::optional<PendingUpdate> pendingUpdate(const fs::path& dir, const AppVersion& current)
{
    if (!current.valid) return std::nullopt;
    removeOld(dir, current);
    std::optional<PendingUpdate> best;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path p = it->path();
        if (p.extension() != L".exe") continue;
        const AppVersion v = versionOfInstaller(p);
        if (!v.valid || compareVersions(v, current) <= 0) continue;
        if (best && compareVersions(v, best->version) <= 0) continue;
        const std::string want = lower(readSmallFile(hashPath(p)));
        if (!isHex64(want) || sha256OfFile(p) != want) continue;
        best = PendingUpdate{v, p};
    }
    return best;
}

AppVersion attemptedUpdate(const fs::path& dir, const AppVersion& current)
{
    const fs::path file = dir / kAttemptedName;
    const AppVersion v = parseVersion(readSmallFile(file, 64));
    if (v.valid && current.valid && compareVersions(current, v) >= 0) {
        std::error_code ec;
        fs::remove(file, ec);
        return {};
    }
    return v;
}

void markAttempted(const fs::path& dir, const AppVersion& v)
{
    std::error_code ec;
    fs::create_directories(dir, ec);
    writeFile(dir / kAttemptedName, versionText(v));
}

Updater::~Updater()
{
    cancel_ = true;
    if (worker_.joinable()) worker_.join();
}

void Updater::start(const AppVersion& current, const fs::path& dir, UpdateOps ops, bool download)
{
    if (busy_.exchange(true)) return;
    if (worker_.joinable()) worker_.join();
    cancel_ = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        status_ = UpdateStatus{};
        status_.step = UpdateStep::Checking;
    }
    worker_ = std::thread([this, current, dir, ops = std::move(ops), download] {
        const UpdateStatus last = runUpdate(
            current, dir, ops, download,
            [this](const UpdateStatus& s) {
                std::lock_guard<std::mutex> lock(mutex_);
                status_ = s;
            },
            &cancel_);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            status_ = last;
        }
        busy_ = false;
    });
}

void Updater::cancel()
{
    cancel_ = true;
}

UpdateStatus Updater::status() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return status_;
}

void Updater::set(const UpdateStatus& s)
{
    if (busy_.load()) return;
    std::lock_guard<std::mutex> lock(mutex_);
    status_ = s;
}

}  // namespace paradox::app
