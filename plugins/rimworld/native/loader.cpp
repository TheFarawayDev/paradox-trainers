// The part of the RimWorld trainer that Paradox loads into the game. RimWorld runs on .NET, so this
// DLL only opens the door: it waits for the game's runtime, hands it the helper it carries inside
// (../managed) and starts it. The helper does everything else.
//
// The shared block (docs/platform/CHEAT_FILE.md, "In-game helpers") is found through the reserved
// bytes at 0x28 of this module's own header.
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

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

// From the .NET hosting interface (hostfxr.h, coreclr_delegates.h).
using GetDelegateFn = int(__cdecl*)(void* context, int type, void** out);
using LoadBytesFn = int(__stdcall*)(const void* assembly, size_t assemblySize, const void* symbols, size_t symbolsSize, void* loadContext, void* reserved);
using GetFunctionFn = int(__stdcall*)(const wchar_t* type, const wchar_t* method, const wchar_t* delegateType, void* loadContext, void* reserved, void** out);
using EntryFn = int(__stdcall*)(void* arg, int size);
constexpr int kGetFunctionPointer = 6, kLoadAssemblyBytes = 8;

DWORD WINAPI run(void*)
{
    const HRSRC res = FindResourceW(g_self, L"HELPER", RT_RCDATA);
    const HGLOBAL data = res ? LoadResource(g_self, res) : nullptr;
    const void* bytes = data ? LockResource(data) : nullptr;
    if (!bytes) {
        fail("A part of this trainer is missing or damaged. Get a fresh copy of Paradox.");
        return 0;
    }
    EntryFn start = nullptr;
    bool given = false;
    for (int tries = 0;; ++tries) {
        Sleep(tries ? 500 : 100);
        if (!start) {
            const HMODULE fxr = GetModuleHandleW(L"hostfxr.dll");
            if (!fxr || !GetModuleHandleW(L"coreclr.dll")) {
                // The game before its move to .NET never loads these.
                if (tries == 240) fail("This trainer needs RimWorld 1.7 or newer.");
                continue;
            }
            const auto getDelegate = reinterpret_cast<GetDelegateFn>(reinterpret_cast<void*>(GetProcAddress(fxr, "hostfxr_get_runtime_delegate")));
            LoadBytesFn load = nullptr;
            GetFunctionFn find = nullptr;
            if (!getDelegate || getDelegate(nullptr, kLoadAssemblyBytes, reinterpret_cast<void**>(&load)) != 0 || !load ||
                getDelegate(nullptr, kGetFunctionPointer, reinterpret_cast<void**>(&find)) != 0 || !find) {
                if (tries >= 120) {
                    fail("This version of the game is not supported yet.");
                    return 0;
                }
                continue;
            }
            if (!given && load(bytes, SizeofResource(g_self, res), nullptr, 0, nullptr, nullptr) != 0) {
                if (tries >= 120) {
                    fail("This version of the game is not supported yet.");
                    return 0;
                }
                continue;
            }
            given = true;
            if (find(L"ParadoxRimWorld.Host, paradox_rimworld_managed", L"Start", nullptr, nullptr, nullptr, reinterpret_cast<void**>(&start)) != 0 || !start) {
                fail("This version of the game is not supported yet.");
                return 0;
            }
            g_block.text[0] = 0;
            g_block.state = 0;
        }
        if (start(&g_block, sizeof g_block) != 1) return 0;   // 1: the game is still loading
    }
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
    auto* slot = reinterpret_cast<uint64_t*>(reinterpret_cast<uint8_t*>(self) + 0x28);
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof *slot, PAGE_READWRITE, &old)) return FALSE;
    *slot = reinterpret_cast<uint64_t>(&g_block);
    VirtualProtect(slot, sizeof *slot, old, &old);
    const HANDLE thread = CreateThread(nullptr, 0, run, nullptr, 0, nullptr);
    if (!thread) return FALSE;
    CloseHandle(thread);
    return TRUE;
}
