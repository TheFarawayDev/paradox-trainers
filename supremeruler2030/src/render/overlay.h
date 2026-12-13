// D3D11 overlay: hooks IDXGISwapChain::Present / ResizeBuffers (vtable taken from a throwaway
// device + swapchain created on a hidden window), subclasses the game window's WndProc,
// and drives Dear ImGui (Win32 + DX11 backends). Implementation: overlay.cpp.
#pragma once
#include <cstdint>

struct HWND__;
struct ID3D11Device;
struct ID3D11DeviceContext;

namespace sc::overlay {
using FrameFn = void (*)();   // called inside ImGui::NewFrame()/Render() every Present, on the render thread

bool Init(FrameFn onFrame);   // installs hooks; ImGui itself is created lazily on the first Present
void Shutdown();              // restores WndProc, removes hooks, destroys ImGui (safe to call twice)

bool Ready();                 // ImGui initialised and drawing
bool MenuVisible();
void SetMenuVisible(bool v);
int  ToggleKey();             // virtual-key code, default VK_INSERT (cfg "ui.toggle_key")
void SetToggleKey(int vk);

HWND__*              Window();
ID3D11Device*        Device();
ID3D11DeviceContext* Context();
float                DpiScale();   // from the game window's monitor
uint64_t             FrameCount();

// Callbacks run on the thread that calls Present (the game's main thread in SR2030) before the
// UI frame. The sync engine uses this as a fallback "game thread pump" when no simulation hook
// is available.
using PumpFn = void (*)();
void SetGameThreadPump(PumpFn fn);
}
