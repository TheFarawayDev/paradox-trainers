// A 32-bit "game" for the engine's 32-bit test (../test_helper.cpp): two ships that earn money, and
// no global that leads to them but the one that home() reads. Its functions are written in assembly so that their bytes, which
// the test's signatures and patch spell, never change with the compiler.
#include <windows.h>

struct Ship {
    int id;
    int money;
    int ticks;
    Ship* mate;
};

static Ship* g_home = nullptr;

// Runs for every ship: money += 1.
__declspec(naked) static void __fastcall earn(Ship*)
{
    __asm {
        push ebp
        mov ebp, esp
        inc dword ptr [ecx + 8]
        inc dword ptr [ecx + 4]
        mov eax, [ecx + 4]
        pop ebp
        ret
    }
}

// Runs for the player's ship only.
__declspec(naked) static void __fastcall look(Ship*)
{
    __asm {
        push ebp
        mov ebp, esp
        sub esp, 0x44
        mov eax, [ecx]
        test eax, eax
        mov esp, ebp
        pop ebp
        ret
    }
}

// Reads the global: its address is in the code, where Windows adjusts it when the game loads.
__declspec(naked) static int home()
{
    __asm {
        mov eax, g_home
        mov eax, [eax + 4]
        xor edx, edx
        ret
    }
}

int main()
{
    Ship* player = new Ship{0, 100, 0, nullptr};
    player->mate = new Ship{1, 100, 0, player};
    g_home = player;
    for (int i = 0; i < 24'000; ++i) {
        look(player);
        earn(player);
        earn(player->mate);
        home();
        Sleep(5);
    }
    return 0;
}
