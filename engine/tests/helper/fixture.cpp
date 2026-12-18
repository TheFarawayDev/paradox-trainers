// A stand-in for an in-game helper (docs/platform/CHEAT_FILE.md, "In-game helpers"): the same shared
// block and slots, without a game behind them. One toggle, one button, one number and a list that
// appears a moment after the helper is ready.
#include <windows.h>

#include <cstdint>

namespace {

#pragma pack(push, 1)
struct Block {
    char magic[8] = {'P', 'D', 'X', 'P', 'L', 'U', 'G', '1'};
    volatile uint64_t alive = 0;
    volatile uint32_t state = 0;
    uint32_t reserved = 0;
    char text[168] = {};
    struct {
        uint64_t data;
        uint32_t capacity;
        volatile uint32_t size;
    } lists[8] = {};
};
#pragma pack(pop)

struct Slot {
    uint64_t key;
    volatile uint32_t value;
    uint32_t pad[5];
};
static_assert(sizeof(Slot) == 32);

constexpr uint64_t key(const char* s)
{
    uint64_t h = 14695981039346656037ull;
    for (; *s; ++s) h = (h ^ static_cast<uint8_t>(*s)) * 1099511628211ull;
    return h;
}

Block g_block;
Slot g_flag{key("flag"), 0, {}}, g_press{key("press"), 0, {}}, g_number{key("number"), 7, {}}, g_presses{key("presses"), 0, {}}, g_seen{key("seen"), 0, {}};
Slot g_late{key("late"), 1, {}};
// The lists hold 64-bit addresses, also when this is built as a 32-bit DLL.
uint64_t g_list[8] = {}, g_second[8] = {};

uint64_t at(const void* p) { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(p)); }

DWORD WINAPI run(void*)
{
    Sleep(400);
    const Slot* first[] = {&g_flag, &g_press, &g_number, &g_presses, &g_seen};
    for (size_t i = 0; i < 5; ++i) g_list[i] = at(first[i]);
    g_second[0] = at(&g_late);
    g_block.lists[0] = {at(g_list), 8, 5};
    g_block.lists[1] = {at(g_second), 8, 0};
    g_block.state = 1;
    const uint64_t start = GetTickCount64();
    for (;;) {
        Sleep(20);
        const uint64_t now = GetTickCount64();
        if (now - start > 1500) g_block.lists[1].size = 1;
        if (InterlockedExchange(reinterpret_cast<volatile LONG*>(&g_press.value), 0)) ++g_presses.value;
        // "seen": whether Paradox is there and the toggle is written, as a real helper would judge it.
        if (g_flag.value == 1) g_flag.value = 0xFF;
        g_seen.value = (now - g_block.alive < 3000 ? 1u : 0u) | (g_flag.value ? 2u : 0u);
        if (g_number.value == 99) {
            lstrcpynA(g_block.text, "Cheats are off in a multiplayer game.", sizeof g_block.text);
            g_block.state = 3;
            g_block.lists[0].size = 0;
        }
    }
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID)
{
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    auto* slot = reinterpret_cast<uint64_t*>(reinterpret_cast<uint8_t*>(self) + 0x28);
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof *slot, PAGE_READWRITE, &old)) return FALSE;
    *slot = at(&g_block);
    VirtualProtect(slot, sizeof *slot, old, &old);
    CloseHandle(CreateThread(nullptr, 0, run, nullptr, 0, nullptr));
    return TRUE;
}
