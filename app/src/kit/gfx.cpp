#include "kit/gfx.h"

#include <wincodec.h>

#include <cstring>
#include <filesystem>
#include <vector>

namespace paradox::ui::gfx {

namespace {
std::string Narrow(const std::wstring& w)
{
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}
}  // namespace

bool CreateDevice(Gfx& g, HWND hwnd, bool warp)
{
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL got{};
    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    if (!hwnd) {
        return SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels, 3, D3D11_SDK_VERSION, &g.device, &got, &g.context));
    }
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    const D3D_DRIVER_TYPE type = warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE;
    return SUCCEEDED(D3D11CreateDeviceAndSwapChain(nullptr, type, nullptr, flags, levels, 3, D3D11_SDK_VERSION, &sd, &g.swapChain,
                                                   &g.device, &got, &g.context));
}

bool CreateSwapTarget(Gfx& g)
{
    ID3D11Texture2D* back = nullptr;
    if (FAILED(g.swapChain->GetBuffer(0, IID_PPV_ARGS(&back)))) return false;
    const HRESULT hr = g.device->CreateRenderTargetView(back, nullptr, &g.rtv);
    back->Release();
    return SUCCEEDED(hr);
}

bool CreateOffscreenTarget(Gfx& g, UINT w, UINT h)
{
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (FAILED(g.device->CreateTexture2D(&td, nullptr, &g.offscreen))) return false;
    return SUCCEEDED(g.device->CreateRenderTargetView(g.offscreen, nullptr, &g.rtv));
}

bool SavePng(const std::wstring& path, const uint8_t* bgra, UINT w, UINT h, UINT pitch, std::string& err)
{
    IWICImagingFactory* factory = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    bool ok = false;
    do {
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) { err = "WIC is not available"; break; }
        if (FAILED(factory->CreateStream(&stream)) || FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) { err = "cannot create " + Narrow(path); break; }
        if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) || FAILED(encoder->Initialize(stream, WICBitmapEncoderNoCache))) { err = "PNG encoder failed"; break; }
        if (FAILED(encoder->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr)) || FAILED(frame->SetSize(w, h))) { err = "PNG frame failed"; break; }
        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
        if (FAILED(frame->SetPixelFormat(&fmt)) || fmt != GUID_WICPixelFormat32bppBGRA) { err = "PNG pixel format not supported"; break; }
        if (FAILED(frame->WritePixels(h, pitch, pitch * h, const_cast<BYTE*>(bgra)))) { err = "writing pixels failed"; break; }
        if (FAILED(frame->Commit()) || FAILED(encoder->Commit())) { err = "saving the PNG failed"; break; }
        ok = true;
    } while (false);
    SafeRelease(frame);
    SafeRelease(encoder);
    SafeRelease(stream);
    SafeRelease(factory);
    return ok;
}

bool SaveOffscreen(Gfx& g, const std::wstring& path, std::string& err)
{
    if (!g.offscreen) {
        err = "there is no offscreen target";
        return false;
    }
    D3D11_TEXTURE2D_DESC td{};
    g.offscreen->GetDesc(&td);
    const UINT h = td.Height, w = td.Width;
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* staging = nullptr;
    if (FAILED(g.device->CreateTexture2D(&td, nullptr, &staging))) {
        err = "cannot read the picture back";
        return false;
    }
    g.context->CopyResource(staging, g.offscreen);
    D3D11_MAPPED_SUBRESOURCE map{};
    bool ok = false;
    if (SUCCEEDED(g.context->Map(staging, 0, D3D11_MAP_READ, 0, &map))) {
        std::vector<uint8_t> px(static_cast<size_t>(map.RowPitch) * h);
        std::memcpy(px.data(), map.pData, px.size());
        g.context->Unmap(staging, 0);
        for (size_t i = 3; i < px.size(); i += 4) px[i] = 0xFF;   // opaque
        std::error_code ec;
        const std::filesystem::path out(path);
        if (out.has_parent_path()) std::filesystem::create_directories(out.parent_path(), ec);
        ok = SavePng(path, px.data(), w, h, map.RowPitch, err);
    } else {
        err = "cannot read the picture back";
    }
    staging->Release();
    return ok;
}

}  // namespace paradox::ui::gfx
