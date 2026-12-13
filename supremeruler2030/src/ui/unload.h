// Unload handshake between the UI and the DLL's lifetime code (dllmain).
// The Settings page sets g_unloadRequested; the owner of the DLL lifetime polls it, then tears
// everything down. Defined in ui.cpp.
#pragma once
#include <atomic>

namespace sc {
extern std::atomic<bool> g_unloadRequested;
}

namespace sc::ui {
// Stops UI background work (memory-scanner worker thread) and frees its buffers. Call from the
// unload thread before overlay::Shutdown() - never from DllMain (it joins a thread).
// Safe to call more than once.
void Shutdown();
}
