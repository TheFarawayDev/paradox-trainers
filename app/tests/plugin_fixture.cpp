// A DLL that does nothing: the in-game trainer launcher's test loads it into the test's own copy
// of the Paradox RE target, never into anything else.
#include <windows.h>

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
