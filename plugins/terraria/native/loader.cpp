// The part of the Terraria trainer that Paradox loads into the game. Terraria is a 32-bit .NET Framework
// game, so this DLL is built for 32-bit (x86/CMakeLists.txt) and only opens the door: once the game's
// window is up it asks the game's own .NET runtime to run the helper that ships next to it
// (paradox_terraria_managed.dll, from ../managed). The helper does everything else.
//
// The shared block (docs/platform/CHEAT_FILE.md, "In-game helpers") is found through the reserved
// bytes at 0x28 of this module's own header. Its pointers are 64-bit wide here too.
#include <windows.h>

#include <unknwn.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace {

#pragma pack(push, 1)
struct Block {
    char magic[8] = {'P', 'D', 'X', 'P', 'L', 'U', 'G', '1'};
    volatile uint64_t alive = 0;    // written by Paradox ten times a second: GetTickCount64
    volatile uint32_t state = 0;    // 0 starting, 1 ready, 2 cannot work here, 3 off for now
    uint32_t reserved = 0;
    char text[168] = {};            // for 2 and 3: why, for the player
    struct {
        uint64_t data;
        uint32_t capacity, size;
    } lists[8] = {};                // of pointers to slots { u64 key, 4-byte value, ... }
};
#pragma pack(pop)
static_assert(offsetof(Block, lists) == 0xC0);

alignas(64) Block g_block;
HMODULE g_self = nullptr;

void fail(const char* why)
{
    strncpy_s(g_block.text, why, _TRUNCATE);
    g_block.state = 2;
}

constexpr char kUnsupported[] = "This version of the game is not supported yet.";
constexpr char kMissing[] = "A part of this trainer is missing or damaged. Get a fresh copy of Paradox.";

// The three interfaces of the .NET Framework's hosting API this needs (metahost.h and mscoree.h of the
// .NET Framework SDK), declared here in their order so the build does not need that SDK.
struct ICLRRuntimeInfo : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetVersionString(LPWSTR, DWORD*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetRuntimeDirectory(LPWSTR, DWORD*) = 0;
    virtual HRESULT STDMETHODCALLTYPE IsLoaded(HANDLE, BOOL*) = 0;
    virtual HRESULT STDMETHODCALLTYPE LoadErrorString(UINT, LPWSTR, DWORD*, LONG) = 0;
    virtual HRESULT STDMETHODCALLTYPE LoadLibrary(LPCWSTR, HMODULE*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProcAddress(LPCSTR, LPVOID*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetInterface(REFCLSID, REFIID, LPVOID*) = 0;
};

struct ICLRMetaHost : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetRuntime(LPCWSTR, REFIID, LPVOID*) = 0;
};

struct ICLRRuntimeHost : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Start() = 0;
    virtual HRESULT STDMETHODCALLTYPE Stop() = 0;
    virtual HRESULT STDMETHODCALLTYPE SetHostControl(IUnknown*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCLRControl(IUnknown**) = 0;
    virtual HRESULT STDMETHODCALLTYPE UnloadAppDomain(DWORD, BOOL) = 0;
    virtual HRESULT STDMETHODCALLTYPE ExecuteInAppDomain(DWORD, void*, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCurrentAppDomainId(DWORD*) = 0;
    virtual HRESULT STDMETHODCALLTYPE ExecuteApplication(LPCWSTR, DWORD, LPCWSTR*, DWORD, LPCWSTR*, int*) = 0;
    virtual HRESULT STDMETHODCALLTYPE ExecuteInDefaultAppDomain(LPCWSTR assembly, LPCWSTR type, LPCWSTR method, LPCWSTR argument, DWORD* result) = 0;
};

constexpr GUID kClsidMetaHost = {0x9280188d, 0x0e8e, 0x4867, {0xb3, 0x0c, 0x7f, 0xa8, 0x38, 0x84, 0xe8, 0xde}};
constexpr GUID kIidMetaHost = {0xD332DB9E, 0xB9B3, 0x4125, {0x82, 0x07, 0xA1, 0x48, 0x84, 0xF5, 0x32, 0x16}};
constexpr GUID kIidRuntimeInfo = {0xBD39D1D2, 0xBA2F, 0x486a, {0x89, 0xB0, 0xB4, 0xB0, 0xCB, 0x46, 0x68, 0x91}};
constexpr GUID kClsidRuntimeHost = {0x90F1A06E, 0x7712, 0x4762, {0x86, 0xB5, 0x7A, 0x5E, 0xBA, 0x6B, 0xDB, 0x02}};
constexpr GUID kIidRuntimeHost = {0x90F1A06C, 0x7712, 0x4762, {0x86, 0xB5, 0x7A, 0x5E, 0xBA, 0x6B, 0xDB, 0x02}};

template <class T>
struct Com {
    T* p = nullptr;
    ~Com()
    {
        if (p) p->Release();
    }
};

// The game draws its window once its own code is fully up; nothing of it is touched before that.
BOOL CALLBACK findWindow(HWND w, LPARAM found)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(w) || GetWindow(w, GW_OWNER)) return TRUE;
    *reinterpret_cast<bool*>(found) = true;
    return FALSE;
}

bool gameWindow()
{
    bool found = false;
    EnumWindows(findWindow, reinterpret_cast<LPARAM>(&found));
    return found;
}

DWORD WINAPI run(void*)
{
    wchar_t self[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(g_self, self, MAX_PATH);
    std::wstring helper(self, n);
    helper = helper.substr(0, helper.find_last_of(L"\\/") + 1) + L"paradox_terraria_managed.dll";
    if (!n || n >= MAX_PATH || GetFileAttributesW(helper.c_str()) == INVALID_FILE_ATTRIBUTES) {
        fail(kMissing);
        return 0;
    }

    // Up to two minutes for the game's runtime and window.
    int seen = 0;
    for (int tries = 0; seen < 4; ++tries) {
        Sleep(500);
        if (GetModuleHandleW(L"clr.dll") && gameWindow()) {
            ++seen;
        } else if (tries > 240) {
            fail(kUnsupported);
            return 0;
        }
    }

    using CreateFn = HRESULT(WINAPI*)(REFCLSID, REFIID, LPVOID*);
    const HMODULE mscoree = GetModuleHandleW(L"mscoree.dll");
    const auto create = mscoree ? reinterpret_cast<CreateFn>(reinterpret_cast<void*>(GetProcAddress(mscoree, "CLRCreateInstance"))) : nullptr;
    Com<ICLRMetaHost> meta;
    Com<ICLRRuntimeInfo> info;
    Com<ICLRRuntimeHost> host;
    if (!create || FAILED(create(kClsidMetaHost, kIidMetaHost, reinterpret_cast<void**>(&meta.p))) ||
        FAILED(meta.p->GetRuntime(L"v4.0.30319", kIidRuntimeInfo, reinterpret_cast<void**>(&info.p))) ||
        FAILED(info.p->GetInterface(kClsidRuntimeHost, kIidRuntimeHost, reinterpret_cast<void**>(&host.p)))) {
        fail(kUnsupported);
        return 0;
    }
    // The helper's Start(string) gets the block's address and answers 0 running, 1 not yet, 2 given up.
    const std::wstring argument = std::to_wstring(reinterpret_cast<uintptr_t>(&g_block));
    for (int tries = 0; tries < 240; ++tries) {
        DWORD result = 2;
        if (FAILED(host.p->ExecuteInDefaultAppDomain(helper.c_str(), L"ParadoxTerraria.Host", L"Start", argument.c_str(), &result))) result = 2;
        if (result == 0) return 0;
        if (result != 1) break;
        Sleep(500);
    }
    if (g_block.state != 2) fail(kUnsupported);
    return 0;
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID)
{
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    g_self = self;
    DisableThreadLibraryCalls(self);
    // The helper's code is called by the game from now on, so this module never leaves.
    HMODULE pinned = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&DllMain), &pinned);
    // Paradox reads eight bytes there: the address, then the header's zeros.
    auto* slot = reinterpret_cast<uint64_t*>(reinterpret_cast<uint8_t*>(self) + 0x28);
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof *slot, PAGE_READWRITE, &old)) return FALSE;
    *slot = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&g_block));
    VirtualProtect(slot, sizeof *slot, old, &old);
    const HANDLE thread = CreateThread(nullptr, 0, run, nullptr, 0, nullptr);
    if (!thread) return FALSE;
    CloseHandle(thread);
    return TRUE;
}
