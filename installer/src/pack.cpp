#include "pack.h"

#include <windows.h>

#include <compressapi.h>

#include <cstring>

namespace paradox::setup {

namespace {

constexpr char kMagic[8] = {'P', 'D', 'X', 'P', 'A', 'C', 'K', '1'};
constexpr size_t kHeader = sizeof(kMagic) + sizeof(uint64_t) + sizeof(uint32_t);
constexpr uint64_t kMaxRaw = 1ull << 30;   // 1 GiB: far above any real payload

template <class T>
void Put(std::vector<uint8_t>& out, T v)
{
    const auto* p = reinterpret_cast<const uint8_t*>(&v);
    out.insert(out.end(), p, p + sizeof(T));
}

template <class T>
bool Get(const uint8_t*& p, const uint8_t* end, T& v)
{
    if (static_cast<size_t>(end - p) < sizeof(T)) return false;
    std::memcpy(&v, p, sizeof(T));
    p += sizeof(T);
    return true;
}

}  // namespace

uint32_t Crc32(const uint8_t* data, size_t size)
{
    static uint32_t table[256];
    static bool built = false;
    if (!built) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        built = true;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i) crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

bool SafeRelPath(const std::string& path)
{
    if (path.empty() || path.size() > 240) return false;
    if (path.front() == '/' || path.back() == '/') return false;
    size_t start = 0;
    while (start <= path.size()) {
        size_t end = path.find('/', start);
        if (end == std::string::npos) end = path.size();
        const std::string part = path.substr(start, end - start);
        if (part.empty() || part == "." || part == "..") return false;
        if (part.back() == '.' || part.back() == ' ') return false;
        for (const char c : part) {
            const auto u = static_cast<unsigned char>(c);
            if (u < 0x20 || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') return false;
        }
        start = end + 1;
    }
    return true;
}

bool WritePack(const std::vector<PackFile>& files, std::vector<uint8_t>& out, std::string& err)
{
    std::vector<uint8_t> raw;
    size_t total = sizeof(uint32_t);
    for (const PackFile& f : files) total += sizeof(uint32_t) + f.path.size() + sizeof(uint64_t) + f.data.size();
    if (total > kMaxRaw) {
        err = "the payload is too large";
        return false;
    }
    raw.reserve(total);
    Put(raw, static_cast<uint32_t>(files.size()));
    for (const PackFile& f : files) {
        if (!SafeRelPath(f.path)) {
            err = "not a safe relative path: " + f.path;
            return false;
        }
        Put(raw, static_cast<uint32_t>(f.path.size()));
        raw.insert(raw.end(), f.path.begin(), f.path.end());
        Put(raw, static_cast<uint64_t>(f.data.size()));
        raw.insert(raw.end(), f.data.begin(), f.data.end());
    }

    COMPRESSOR_HANDLE h = nullptr;
    if (!CreateCompressor(COMPRESS_ALGORITHM_LZMS, nullptr, &h)) {
        err = "the Windows compressor is not available";
        return false;
    }
    SIZE_T need = 0;
    Compress(h, raw.data(), raw.size(), nullptr, 0, &need);   // asks for the size
    std::vector<uint8_t> packed(need ? need : raw.size() + 4096);
    SIZE_T written = 0;
    const BOOL ok = Compress(h, raw.data(), raw.size(), packed.data(), packed.size(), &written);
    CloseCompressor(h);
    if (!ok) {
        err = "compressing failed (Windows error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    out.clear();
    out.reserve(kHeader + written);
    out.insert(out.end(), kMagic, kMagic + sizeof(kMagic));
    Put(out, static_cast<uint64_t>(raw.size()));
    Put(out, Crc32(raw.data(), raw.size()));
    out.insert(out.end(), packed.begin(), packed.begin() + static_cast<ptrdiff_t>(written));
    return true;
}

bool ReadPack(const uint8_t* data, size_t size, std::vector<PackFile>& out, std::string& err)
{
    out.clear();
    if (!data || size < kHeader || std::memcmp(data, kMagic, sizeof(kMagic)) != 0) {
        err = "the installer's files are missing or damaged";
        return false;
    }
    const uint8_t* p = data + sizeof(kMagic);
    const uint8_t* const end = data + size;
    uint64_t rawSize = 0;
    uint32_t crc = 0;
    Get(p, end, rawSize);
    Get(p, end, crc);
    if (rawSize < sizeof(uint32_t) || rawSize > kMaxRaw) {
        err = "the installer's files are damaged";
        return false;
    }
    std::vector<uint8_t> raw(static_cast<size_t>(rawSize));
    DECOMPRESSOR_HANDLE h = nullptr;
    if (!CreateDecompressor(COMPRESS_ALGORITHM_LZMS, nullptr, &h)) {
        err = "the Windows decompressor is not available";
        return false;
    }
    SIZE_T written = 0;
    const BOOL ok = Decompress(h, p, static_cast<SIZE_T>(end - p), raw.data(), raw.size(), &written);
    CloseDecompressor(h);
    if (!ok || written != raw.size() || Crc32(raw.data(), raw.size()) != crc) {
        err = "the installer's files are damaged. Download it again";
        return false;
    }

    const uint8_t* q = raw.data();
    const uint8_t* const qend = raw.data() + raw.size();
    uint32_t count = 0;
    if (!Get(q, qend, count) || count > 100000) {
        err = "the installer's files are damaged";
        return false;
    }
    out.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t pathLen = 0;
        uint64_t fileSize = 0;
        if (!Get(q, qend, pathLen) || pathLen > static_cast<size_t>(qend - q)) {
            err = "the installer's files are damaged";
            out.clear();
            return false;
        }
        PackFile f;
        f.path.assign(reinterpret_cast<const char*>(q), pathLen);
        q += pathLen;
        if (!Get(q, qend, fileSize) || fileSize > static_cast<uint64_t>(qend - q) || !SafeRelPath(f.path)) {
            err = "the installer's files are damaged";
            out.clear();
            return false;
        }
        f.data.assign(q, q + fileSize);
        q += fileSize;
        out.push_back(std::move(f));
    }
    return true;
}

}  // namespace paradox::setup
