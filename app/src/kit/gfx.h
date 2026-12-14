// The Direct3D 11 device behind a kit window: the swap chain of a real window, or an offscreen
// target for the render harness (--screenshot), which is saved as a PNG. Shared by Paradox.exe and
// the installer.
#pragma once

#include <windows.h>

#include <d3d11.h>
#include <dxgi.h>

#include <cstdint>
#include <string>

namespace paradox::ui::gfx {

template <class T>
void SafeRelease(T*& p)
{
    if (p) {
        p->Release();
        p = nullptr;
    }
}

struct Gfx {
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    IDXGISwapChain* swapChain = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11Texture2D* offscreen = nullptr;   // render harness target

    void releaseTarget() { SafeRelease(rtv); }
    void release()
    {
        releaseTarget();
        SafeRelease(offscreen);
        SafeRelease(swapChain);
        SafeRelease(context);
        SafeRelease(device);
    }
};

// With a window: a device and a swap chain for it (hardware, or WARP when 'warp'). Without one
// (hwnd null): a WARP device for offscreen rendering.
bool CreateDevice(Gfx& g, HWND hwnd, bool warp);
bool CreateSwapTarget(Gfx& g);
bool CreateOffscreenTarget(Gfx& g, UINT w, UINT h);
bool SavePng(const std::wstring& path, const uint8_t* bgra, UINT w, UINT h, UINT pitch, std::string& err);
// Saves the offscreen target as an opaque PNG, creating the file's folder when it is missing.
bool SaveOffscreen(Gfx& g, const std::wstring& path, std::string& err);

}  // namespace paradox::ui::gfx
