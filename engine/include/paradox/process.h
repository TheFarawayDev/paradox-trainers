// Paradox engine: a game process seen from outside (ReadProcessMemory / WriteProcessMemory).
//
// Access rights are the least needed: open() asks for PROCESS_QUERY_LIMITED_INFORMATION |
// PROCESS_VM_READ (plus SYNCHRONIZE to notice the exit); enableWrite() adds a second handle with
// PROCESS_VM_WRITE | PROCESS_VM_OPERATION, which the engine requests only for the first write
// (or when a capture signature is hooked; that handle can also query the address space).
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "paradox/sigs.h"
#include "paradox/types.h"

namespace paradox {

struct ModuleInfo {
    std::string name;        // file name, UTF-8 ("target.exe")
    std::wstring path;       // full path
    uint64_t base = 0;
    uint32_t size = 0;
};

// Process ids whose exe file name equals 'exeName' (case-insensitive). Uses a Toolhelp snapshot
// of process names only: no process is opened.
std::vector<uint32_t> findProcessesByName(std::wstring_view exeName);

// Anti-cheat detection by loaded module name (case-insensitive). Returns the product name
// ("EasyAntiCheat", "BattlEye", ...) or nullptr. See knownAntiCheatModules() for the list.
const char* antiCheatForModule(std::string_view moduleName);
struct AntiCheatModule {
    const char* product;
    const char* moduleName;   // exact file name, or a prefix when it ends with '*'
};
const std::vector<AntiCheatModule>& knownAntiCheatModules();

class Process {
public:
    Process() = default;
    ~Process();
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    bool open(uint32_t pid, std::string& err);   // read-only rights (see the file comment)
    bool enableWrite(std::string& err);          // adds VM_WRITE | VM_OPERATION (idempotent)
    void close();

    bool isOpen() const { return read_ != nullptr; }
    bool canWrite() const { return write_ != nullptr; }
    uint32_t pid() const { return pid_; }
    bool is32Bit() const { return is32_; }       // a 32-bit program (known from open() on)
    bool isRunning() const;                      // false once the process has exited
    std::wstring imagePath() const;              // full path of the exe
    std::wstring exeName() const;                // file name of the exe

    std::vector<ModuleInfo> modules(std::string* err = nullptr) const;
    std::optional<ModuleInfo> findModule(std::string_view name) const;   // case-insensitive
    std::optional<ModuleInfo> mainModule() const;                        // the exe's module

    bool read(uint64_t address, void* out, size_t n) const;
    bool write(uint64_t address, const void* in, size_t n);   // needs enableWrite()
    bool readValue(uint64_t address, ValueType t, Scalar& out) const;
    // Clamps to the type (see encodeValue) and writes; 'stored' receives the written value.
    bool writeValue(uint64_t address, ValueType t, const Scalar& v, Scalar* stored = nullptr);
    // Writes into code or read-only pages: VirtualProtectEx to RWX, write, restore the old
    // protection, FlushInstructionCache. Needs enableWrite().
    bool writeCode(uint64_t address, const void* in, size_t n, std::string& err);

    // Commits 'size' bytes (rounded up to pages) of zeroed read/write memory within +-2 GB of
    // 'anchor', so that code placed there reaches 'anchor' with a rel32 jump; below 4 GB in a 32-bit
    // program. Needs enableWrite().
    bool allocNear(uint64_t anchor, size_t size, uint64_t& out, std::string& err);
    // One region of the address space, as VirtualQueryEx describes it (MEM_* and PAGE_* constants).
    struct Region {
        uint64_t base = 0, size = 0, allocationBase = 0;
        uint32_t state = 0, protect = 0, type = 0;
    };
    // The region that holds 'address'. Needs enableWrite() (that handle may query the address space).
    bool queryRegion(uint64_t address, Region& out) const;
    // Changes the protection of pages (a PAGE_* constant). Needs enableWrite().
    bool protect(uint64_t address, size_t n, uint32_t protection, std::string& err);

    // Copies a module's headers and sections into a local image (one ReadProcessMemory per section;
    // unreadable pages stay zero).
    bool readImage(const ModuleInfo& m, ModuleImage& out, std::string& err) const;
    // PE TimeDateStamp and SizeOfImage of a loaded module (build identity).
    bool readPeIdentity(uint64_t base, uint32_t& timestamp, uint32_t& sizeOfImage) const;

private:
    void* read_ = nullptr;    // HANDLE with the read rights
    void* write_ = nullptr;   // HANDLE with the write rights (lazily opened)
    uint32_t pid_ = 0;
    bool is32_ = false;
};

}  // namespace paradox
