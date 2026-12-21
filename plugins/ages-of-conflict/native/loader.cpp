// The part of the Ages of Conflict trainer that Paradox loads into the game. Ages of Conflict is a Unity game whose
// code runs in the Mono runtime, so this DLL only opens the door: it waits for that runtime, hands it the
// helper it carries inside (../managed) and starts it. The helper does everything else.
//
// The shared block (docs/platform/CHEAT_FILE.md, "In-game helpers") is found through the reserved
// bytes at 0x28 of this module's own header.
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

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

// The part of Mono's embedding interface this needs (mono/metadata, all __cdecl).
struct MonoDomain;
struct MonoThread;
struct MonoImage;
struct MonoAssembly;
struct MonoClass;
struct MonoMethod;
struct MonoObject;

struct Mono {
    MonoDomain* (*get_root_domain)();
    MonoThread* (*thread_attach)(MonoDomain*);
    void (*thread_detach)(MonoThread*);
    MonoImage* (*image_open_from_data)(const char* data, uint32_t size, int32_t copy, int* status);
    MonoAssembly* (*assembly_load_from)(MonoImage*, const char* name, int* status);
    MonoClass* (*class_from_name)(MonoImage*, const char* space, const char* name);
    MonoMethod* (*class_get_method_from_name)(MonoClass*, const char* name, int params);
    MonoObject* (*runtime_invoke)(MonoMethod*, void* self, void** args, MonoObject** exception);
    void* (*object_unbox)(MonoObject*);

    bool find(HMODULE m)
    {
        const auto get = [m](auto& f, const char* name) {
            f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(reinterpret_cast<void*>(GetProcAddress(m, name)));
            return f != nullptr;
        };
        return get(get_root_domain, "mono_get_root_domain") && get(thread_attach, "mono_thread_attach") && get(thread_detach, "mono_thread_detach") &&
               get(image_open_from_data, "mono_image_open_from_data") && get(assembly_load_from, "mono_assembly_load_from") &&
               get(class_from_name, "mono_class_from_name") && get(class_get_method_from_name, "mono_class_get_method_from_name") &&
               get(runtime_invoke, "mono_runtime_invoke") && get(object_unbox, "mono_object_unbox");
    }
};

constexpr char kUnsupported[] = "This version of the game is not supported yet.";

// Runs with this thread known to the runtime. 0 = running, 1 = not yet, 2 = given up.
int tryStart(const Mono& mono, MonoMethod*& start, const void* bytes, uint32_t size)
{
    if (!start) {
        int status = 0;
        MonoImage* image = mono.image_open_from_data(static_cast<const char*>(bytes), size, 1, &status);
        if (!image || status || !mono.assembly_load_from(image, "paradox_ages_of_conflict_managed", &status) || status) return 2;
        MonoClass* host = mono.class_from_name(image, "ParadoxAgesOfConflict", "Host");
        start = host ? mono.class_get_method_from_name(host, "Start", 2) : nullptr;
        if (!start) return 2;
    }
    void* block = &g_block;
    int size32 = static_cast<int>(sizeof g_block);
    void* args[] = {&block, &size32};
    MonoObject* exception = nullptr;
    MonoObject* result = mono.runtime_invoke(start, nullptr, args, &exception);
    if (exception || !result) return 2;
    return *static_cast<int*>(mono.object_unbox(result));
}

DWORD WINAPI run(void*)
{
    const HRSRC res = FindResourceW(g_self, L"HELPER", RT_RCDATA);
    const HGLOBAL data = res ? LoadResource(g_self, res) : nullptr;
    const void* bytes = data ? LockResource(data) : nullptr;
    if (!bytes) {
        fail("A part of this trainer is missing or damaged. Get a fresh copy of Paradox.");
        return 0;
    }
    Mono mono{};
    bool ready = false;
    MonoMethod* start = nullptr;
    for (int tries = 0;; ++tries) {
        Sleep(tries ? 500 : 100);
        if (!ready) {
            const HMODULE runtime = GetModuleHandleW(L"mono-2.0-bdwgc.dll");
            if (!runtime) {
                if (tries == 240) fail(kUnsupported);
                continue;
            }
            if (!mono.find(runtime)) {
                fail(kUnsupported);
                return 0;
            }
            ready = true;
        }
        MonoDomain* domain = mono.get_root_domain();
        // The game's own window comes after its runtime is fully up.
        if (!domain || !GetModuleHandleW(L"UnityPlayer.dll") || tries < 4) continue;
        MonoThread* thread = mono.thread_attach(domain);
        if (!thread) continue;
        const int r = tryStart(mono, start, bytes, SizeofResource(g_self, res));
        mono.thread_detach(thread);
        if (r == 1) continue;   // the game is still starting
        if (r == 2 && g_block.state != 2) fail(kUnsupported);
        return 0;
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
