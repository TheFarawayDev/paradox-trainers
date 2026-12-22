// Remote process access: see paradox/process.h.
#include "paradox/process.h"

#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstring>
#include <iterator>

#include "util.h"

namespace paradox {

namespace {
HANDLE H(void* p) { return static_cast<HANDLE>(p); }

std::wstring baseName(const std::wstring& path)
{
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

std::string lastErrorText(const char* what)
{
    return detail::format("%s failed (Windows error %lu)", what, GetLastError());
}
}  // namespace

// ------------------------------------------------------------------ discovery and safety
std::vector<uint32_t> findProcessesByName(std::wstring_view exeName)
{
    std::vector<uint32_t> out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof pe;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (CompareStringOrdinal(pe.szExeFile, -1, exeName.data(), static_cast<int>(exeName.size()), TRUE) == CSTR_EQUAL)
                out.push_back(pe.th32ProcessID);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return out;
}

const std::vector<AntiCheatModule>& knownAntiCheatModules()
{
    // Module file names (exact, or a prefix when ending with '*'), compared case-insensitively
    // against every module loaded in the game, the game's own exe included. Kernel-mode products
    // (Vanguard, Ricochet) have no well-known user-mode module, so the games that ship them are
    // matched by their exe name instead.
    static const std::vector<AntiCheatModule> list = {
        {"EasyAntiCheat", "easyanticheat*"},          // EasyAntiCheat.dll, EasyAntiCheat_x64.dll, EasyAntiCheat_EOS*.dll
        {"BattlEye", "beclient*"},                    // BEClient.dll, BEClient_x64.dll
        {"Vanguard", "vgk*"},
        {"Vanguard", "valorant-win64-shipping.exe"},
        {"nProtect GameGuard", "npgg*"},              // npggNT.des, npggNT64.des
        {"nProtect GameGuard", "gamemon*"},           // GameMon.des, GameMon64.des
        {"nProtect GameGuard", "gameguard*"},
        {"XIGNCODE", "x3.xem"},
        {"XIGNCODE", "x3_x64.xem"},
        {"XIGNCODE", "xcorona*"},
        {"XIGNCODE", "xigncode*"},
        {"PunkBuster", "pbcl.dll"},
        {"PunkBuster", "pbcls.dll"},
        {"PunkBuster", "pbsv.dll"},
        {"PunkBuster", "pbag.dll"},
        {"Ricochet", "cod.exe"},
        {"Ricochet", "modernwarfare.exe"},
        {"Ricochet", "blackopscoldwar.exe"},
        {"Ricochet", "vanguard.exe"},
    };
    return list;
}

const char* antiCheatForModule(std::string_view moduleName)
{
    for (const AntiCheatModule& m : knownAntiCheatModules()) {
        const std::string_view pat = m.moduleName;
        if (!pat.empty() && pat.back() == '*') {
            const std::string_view prefix = pat.substr(0, pat.size() - 1);
            if (moduleName.size() >= prefix.size() && detail::iequals(moduleName.substr(0, prefix.size()), prefix))
                return m.product;
        } else if (detail::iequals(moduleName, pat)) {
            return m.product;
        }
    }
    return nullptr;
}

// ------------------------------------------------------------------ Process
Process::~Process() { close(); }

bool Process::open(uint32_t pid, std::string& err)
{
    close();
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ | SYNCHRONIZE, FALSE, pid);
    if (!h) {
        err = detail::format("cannot open process %lu (Windows error %lu)", static_cast<unsigned long>(pid), GetLastError());
        return false;
    }
    read_ = h;
    pid_ = pid;
    BOOL wow = FALSE;
    is32_ = IsWow64Process(h, &wow) && wow;   // Paradox itself is a 64-bit program
    return true;
}

bool Process::enableWrite(std::string& err)
{
    if (write_) return true;
    if (!read_) { err = "process is not open"; return false; }
    // PROCESS_QUERY_INFORMATION: VirtualQueryEx, for allocNear()
    HANDLE h = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION, FALSE, pid_);
    if (!h) {
        err = detail::format("cannot open process %lu for writing (Windows error %lu)", static_cast<unsigned long>(pid_),
                             GetLastError());
        return false;
    }
    write_ = h;
    return true;
}

void Process::close()
{
    if (write_) CloseHandle(H(write_));
    if (read_) CloseHandle(H(read_));
    write_ = read_ = nullptr;
    pid_ = 0;
    is32_ = false;
}

bool Process::isRunning() const
{
    if (!read_) return false;
    return WaitForSingleObject(H(read_), 0) == WAIT_TIMEOUT;
}

std::wstring Process::imagePath() const
{
    if (!read_) return {};
    wchar_t buf[MAX_PATH * 4];
    DWORD n = static_cast<DWORD>(std::size(buf));
    if (!QueryFullProcessImageNameW(H(read_), 0, buf, &n)) return {};
    return std::wstring(buf, n);
}

std::wstring Process::exeName() const { return baseName(imagePath()); }

std::vector<ModuleInfo> Process::modules(std::string* err) const
{
    std::vector<ModuleInfo> out;
    if (!read_) {
        if (err) *err = "process is not open";
        return out;
    }
    std::vector<HMODULE> mods(512);
    for (int attempt = 0; attempt < 4; ++attempt) {
        DWORD needed = 0;
        if (!EnumProcessModulesEx(H(read_), mods.data(), static_cast<DWORD>(mods.size() * sizeof(HMODULE)), &needed,
                                  LIST_MODULES_ALL)) {
            // ERROR_PARTIAL_COPY happens while the process is still starting; retry briefly
            if (attempt == 3) {
                if (err) *err = lastErrorText("EnumProcessModulesEx");
                return out;
            }
            Sleep(20);
            continue;
        }
        const size_t count = needed / sizeof(HMODULE);
        if (count > mods.size()) {
            mods.resize(count + 16);
            continue;
        }
        mods.resize(count);
        break;
    }
    for (HMODULE m : mods) {
        ModuleInfo mi;
        wchar_t path[MAX_PATH * 4];
        const DWORD n = GetModuleFileNameExW(H(read_), m, path, static_cast<DWORD>(std::size(path)));
        mi.path.assign(path, n);
        mi.name = detail::narrow(baseName(mi.path));
        MODULEINFO info{};
        if (GetModuleInformation(H(read_), m, &info, sizeof info)) {
            mi.base = reinterpret_cast<uint64_t>(info.lpBaseOfDll);
            mi.size = info.SizeOfImage;
        } else {
            mi.base = reinterpret_cast<uint64_t>(m);
        }
        out.push_back(std::move(mi));
    }
    return out;
}

std::optional<ModuleInfo> Process::findModule(std::string_view name) const
{
    for (ModuleInfo& m : modules())
        if (detail::iequals(m.name, name)) return std::move(m);
    return std::nullopt;
}

std::optional<ModuleInfo> Process::mainModule() const
{
    const std::string exe = detail::narrow(exeName());
    auto mods = modules();
    for (ModuleInfo& m : mods)
        if (detail::iequals(m.name, exe)) return std::move(m);
    if (!mods.empty()) return std::move(mods.front());
    return std::nullopt;
}

bool Process::read(uint64_t address, void* out, size_t n) const
{
    if (!read_ || n == 0) return n == 0;
    SIZE_T got = 0;
    return ReadProcessMemory(H(read_), reinterpret_cast<LPCVOID>(address), out, n, &got) && got == n;
}

bool Process::write(uint64_t address, const void* in, size_t n)
{
    if (!write_) return false;
    SIZE_T done = 0;
    return WriteProcessMemory(H(write_), reinterpret_cast<LPVOID>(address), in, n, &done) && done == n;
}

bool Process::readValue(uint64_t address, ValueType t, Scalar& out) const
{
    uint8_t buf[kMaxValueBytes] = {};
    if (!read(address, buf, typeSize(t))) return false;
    out = decodeValue(t, buf);
    return true;
}

bool Process::writeValue(uint64_t address, ValueType t, const Scalar& v, Scalar* stored)
{
    uint8_t buf[kMaxValueBytes] = {};
    const Scalar s = encodeValue(t, v, buf);
    if (!write(address, buf, typeSize(t))) return false;
    if (stored) *stored = s;
    return true;
}

bool Process::writeCode(uint64_t address, const void* in, size_t n, std::string& err)
{
    if (!write_) { err = "process is not open for writing"; return false; }
    DWORD old = 0;
    if (!VirtualProtectEx(H(write_), reinterpret_cast<LPVOID>(address), n, PAGE_EXECUTE_READWRITE, &old)) {
        err = lastErrorText("VirtualProtectEx");
        return false;
    }
    SIZE_T done = 0;
    const bool ok = WriteProcessMemory(H(write_), reinterpret_cast<LPVOID>(address), in, n, &done) && done == n;
    if (!ok) err = lastErrorText("WriteProcessMemory");
    DWORD tmp = 0;
    VirtualProtectEx(H(write_), reinterpret_cast<LPVOID>(address), n, old, &tmp);
    FlushInstructionCache(H(write_), reinterpret_cast<LPCVOID>(address), n);
    return ok;
}

bool Process::allocNear(uint64_t anchor, size_t size, uint64_t& out, std::string& err)
{
    out = 0;
    if (!write_) { err = "process is not open for writing"; return false; }
    constexpr uint64_t kGranularity = 0x10000;        // allocation granularity
    constexpr uint64_t kReach = 0x7FF00000;           // a little under 2 GB, so every byte of the block is in reach
    size = (size + 0xFFF) & ~size_t{0xFFF};
    const uint64_t lo = anchor > kReach + kGranularity ? anchor - kReach : kGranularity;
    const uint64_t hi = std::min<uint64_t>(anchor + kReach, is32_ ? 0xFFFE0000ull : 0x7FFFFFFE0000ull);
    // Free blocks in [lo, hi), nearest to 'anchor' first.
    std::vector<uint64_t> candidates;
    uint64_t at = lo;
    while (at < hi) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQueryEx(H(write_), reinterpret_cast<LPCVOID>(at), &mbi, sizeof mbi)) break;
        const uint64_t begin = reinterpret_cast<uint64_t>(mbi.BaseAddress);
        const uint64_t end = begin + mbi.RegionSize;
        if (mbi.State == MEM_FREE) {
            const uint64_t first = (std::max(begin, lo) + kGranularity - 1) & ~(kGranularity - 1);
            const uint64_t limit = std::min(end, hi);
            if (first + size <= limit) {
                const uint64_t last = (limit - size) & ~(kGranularity - 1);
                // the address of this block that is closest to 'anchor'
                candidates.push_back(anchor <= first ? first : anchor >= last ? last : (anchor & ~(kGranularity - 1)));
            }
        }
        if (end <= at) break;
        at = end;
    }
    auto dist = [anchor](uint64_t a) { return a > anchor ? a - anchor : anchor - a; };
    std::sort(candidates.begin(), candidates.end(), [&](uint64_t a, uint64_t b) { return dist(a) < dist(b); });
    for (size_t i = 0; i < candidates.size() && i < 16; ++i) {
        void* p = VirtualAllocEx(H(write_), reinterpret_cast<LPVOID>(candidates[i]), size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (p) {
            out = reinterpret_cast<uint64_t>(p);
            return true;
        }
    }
    err = candidates.empty() ? "no free memory within 2 GB of the game module" : lastErrorText("VirtualAllocEx");
    return false;
}

bool Process::queryRegion(uint64_t address, Region& out) const
{
    MEMORY_BASIC_INFORMATION mbi{};
    if (!write_ || !VirtualQueryEx(H(write_), reinterpret_cast<LPCVOID>(address), &mbi, sizeof mbi)) return false;
    out.base = reinterpret_cast<uint64_t>(mbi.BaseAddress);
    out.size = mbi.RegionSize;
    out.allocationBase = reinterpret_cast<uint64_t>(mbi.AllocationBase);
    out.state = mbi.State;
    out.protect = mbi.Protect;
    out.type = mbi.Type;
    return true;
}

bool Process::protect(uint64_t address, size_t n, uint32_t protection, std::string& err)
{
    if (!write_) { err = "process is not open for writing"; return false; }
    DWORD old = 0;
    if (!VirtualProtectEx(H(write_), reinterpret_cast<LPVOID>(address), n, protection, &old)) {
        err = lastErrorText("VirtualProtectEx");
        return false;
    }
    return true;
}

bool Process::readImage(const ModuleInfo& m, ModuleImage& out, std::string& err) const
{
    out = ModuleImage();
    uint8_t hdr[0x1000];
    if (!read(m.base, hdr, sizeof hdr)) {
        err = "cannot read the PE header of " + m.name;
        return false;
    }
    if (!out.parseHeaders(hdr, sizeof hdr, err)) {
        err = m.name + ": " + err;
        return false;
    }
    out.base = m.base;
    if (out.sizeOfImage == 0 || out.sizeOfImage > (1u << 31)) {
        err = m.name + ": bad SizeOfImage";
        return false;
    }
    out.bytes.assign(out.sizeOfImage, 0);
    std::memcpy(out.bytes.data(), hdr, std::min<size_t>(sizeof hdr, out.bytes.size()));
    for (const ModuleImage::Section& s : out.sections) {
        if (!s.size) continue;
        uint8_t* dst = out.bytes.data() + s.rva;
        if (read(m.base + s.rva, dst, s.size)) continue;
        // fall back to page by page so one unreadable page does not lose the section
        for (uint32_t off = 0; off < s.size; off += 0x1000) {
            const uint32_t n = std::min<uint32_t>(0x1000, s.size - off);
            if (!read(m.base + s.rva + off, dst + off, n)) std::memset(dst + off, 0, n);
        }
    }
    return true;
}

bool Process::readPeIdentity(uint64_t base, uint32_t& timestamp, uint32_t& sizeOfImage) const
{
    uint8_t hdr[0x400];
    if (!read(base, hdr, sizeof hdr)) return false;
    ModuleImage img;
    std::string err;
    if (!img.parseHeaders(hdr, sizeof hdr, err)) {
        // section table may lie beyond 0x400 in unusual images; read a full page
        uint8_t page[0x1000];
        if (!read(base, page, sizeof page) || !img.parseHeaders(page, sizeof page, err)) return false;
    }
    timestamp = img.timestamp;
    sizeOfImage = img.sizeOfImage;
    return true;
}

}  // namespace paradox
