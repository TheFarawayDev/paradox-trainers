// Offscreen UI render harness for Paradox: draws the real sc::ui::Frame() with D3D11 WARP and writes PNGs
// (WIC), using the real theme / widgets / pages and the fake game layer in stubs.cpp.
//
//   harness.exe <outdir> [--scale 1.0|1.25] [--size WxH] [--page <id>] [--tall] [--mp host|solo] [--items]
//   harness.exe <outdir> --all [--items]
//
// See README.md next to this file.
#include "ui/ui.h"
#include "ui/unload.h"
#include "core/core.h"
#include "net/sync.h"
#include "render/overlay.h"
#include "imgui_internal.h"
#include "imgui_impl_dx11.h"

// The scanner page is compiled as part of this translation unit (not separately) so the harness can seed a
// real memory scan + watch list through its internal state. The file itself is unmodified.
#include "ui/page_scanner.cpp"

#include <d3d11.h>
#include <wincodec.h>
#undef small   // rpcndr.h; clashes with theme::Fonts::small
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "user32.lib")

// ------------------------------------------------------------------ stubs.cpp controls
namespace harness {
enum class Mp { Solo, Host, HostClean };
extern bool g_menu;
void SetMp(Mp m);
void SetDpi(float s);
}
namespace sc::ui::detail {
void ResetLayout();
void Navigate(const char* pageId);
bool PillEnabled();
void SetPillEnabled(bool on);
}

namespace {
const char* const kPages[] = {"overview", "countries", "government", "diplomacy", "military", "tech",   "map",
                              "cheats",   "multiplayer", "fields",   "offsets",   "scanner",  "log",    "settings"};

// ------------------------------------------------------------------ ImGui test-engine hooks (item rects + labels)
struct Item {
    ImGuiID     id;
    ImRect      bb;
    std::string label;
    std::string window;
};
std::vector<Item> g_items;                 // items submitted in the current frame
struct LabelSeed { std::string label; ImGuiID seed; };
std::vector<LabelSeed> g_labelSeeds;       // label -> ID-stack top when that item was submitted
std::string g_seekLabel;                   // ItemAdd also matches this label (works for clipped items)
} // namespace

void ImGuiTestEngineHook_ItemAdd(ImGuiContext* ctx, ImGuiID id, const ImRect& bb, const ImGuiLastItemData*) {
    Item it;
    it.id = id;
    it.bb = bb;
    if (ctx->CurrentWindow) {
        it.window = ctx->CurrentWindow->Name;
        // Items scrolled out of view never reach ItemInfo; match the sought label by its ID instead.
        if (!g_seekLabel.empty() && !ctx->CurrentWindow->IDStack.empty()) {
            const ImGuiID seed = ctx->CurrentWindow->IDStack.back();
            if (ImHashStr(g_seekLabel.c_str(), 0, seed) == id) g_labelSeeds.push_back({g_seekLabel, seed});
        }
    }
    g_items.push_back(std::move(it));
}
void ImGuiTestEngineHook_ItemInfo(ImGuiContext* ctx, ImGuiID id, const char* label, ImGuiItemStatusFlags) {
    if (!label) return;
    for (auto it = g_items.rbegin(); it != g_items.rend(); ++it)
        if (it->id == id) {
            it->label = label;
            break;
        }
    if (ctx->CurrentWindow && !ctx->CurrentWindow->IDStack.empty()) {
        const ImGuiID seed = ctx->CurrentWindow->IDStack.back();
        for (LabelSeed& l : g_labelSeeds)
            if (l.label == label) {
                l.seed = seed;
                return;
            }
        g_labelSeeds.push_back({label, seed});
    }
}
void ImGuiTestEngineHook_Log(ImGuiContext*, const char*, ...) {}
const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext*, ImGuiID id) {
    for (const Item& it : g_items)
        if (it.id == id && !it.label.empty()) return it.label.c_str();
    return nullptr;
}

namespace {
// ------------------------------------------------------------------ d3d
ID3D11Device*           g_dev;
ID3D11DeviceContext*    g_ctx;
ID3D11Texture2D*        g_rt;
ID3D11Texture2D*        g_stage;
ID3D11RenderTargetView* g_rtv;
int                     g_w = 0, g_h = 0;
std::function<void()>   g_preUi;   // runs once inside the next frame, before sc::ui::Frame()
std::string             g_out;
bool                    g_dumpItems = false;
float                   g_scale = 1.0f;
harness::Mp             g_mpMode = harness::Mp::Solo;
std::vector<std::string> g_written;

void SetTarget(int w, int h) {
    if (w == g_w && h == g_h && g_rt) return;
    if (g_rtv) {
        g_rtv->Release();
        g_rt->Release();
        g_stage->Release();
    }
    g_w = w;
    g_h = h;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = static_cast<UINT>(w);
    d.Height = static_cast<UINT>(h);
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_RENDER_TARGET;
    g_dev->CreateTexture2D(&d, nullptr, &g_rt);
    g_dev->CreateRenderTargetView(g_rt, nullptr, &g_rtv);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    g_dev->CreateTexture2D(&d, nullptr, &g_stage);
}

void Frame(float dt = 1.0f / 60.0f) {
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(g_w), static_cast<float>(g_h));
    io.DeltaTime = dt;
    ImGui_ImplDX11_NewFrame();
    ImGui::NewFrame();
    g_items.clear();
    // Muted "game map" backdrop so the window's rounded corners and the pill read as an overlay.
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(44, 58, 54, 255));
    if (g_preUi) {
        auto f = std::move(g_preUi);
        g_preUi = nullptr;
        f();
    }
    sc::ui::Frame();
    ImGui::Render();
    const float clear[4] = {0, 0, 0, 1};
    g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
    g_ctx->ClearRenderTargetView(g_rtv, clear);
    D3D11_VIEWPORT vp{0, 0, static_cast<float>(g_w), static_cast<float>(g_h), 0, 1};
    g_ctx->RSSetViewports(1, &vp);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}
void Frames(int n) {
    for (int i = 0; i < n; ++i) Frame();
}

void DumpItems(const std::string& pngPath, int cw, int ch) {
    std::string p = pngPath.substr(0, pngPath.size() - 4) + ".items.tsv";
    FILE* f = nullptr;
    if (fopen_s(&f, p.c_str(), "wb") != 0 || !f) return;
    std::fprintf(f, "x\ty\tw\th\tid\tlabel\twindow\n");
    for (const Item& it : g_items) {
        if (it.bb.Max.x < 0 || it.bb.Max.y < 0 || it.bb.Min.x > cw || it.bb.Min.y > ch) continue;
        std::fprintf(f, "%.1f\t%.1f\t%.1f\t%.1f\t%08X\t%s\t%s\n", it.bb.Min.x, it.bb.Min.y, it.bb.GetWidth(), it.bb.GetHeight(), it.id,
                     it.label.c_str(), it.window.c_str());
    }
    std::fclose(f);
}

bool Save(const std::string& name, int cw = 0, int ch = 0) {
    cw = cw > 0 ? std::min(cw, g_w) : g_w;
    ch = ch > 0 ? std::min(ch, g_h) : g_h;
    const std::string path = g_out + "/" + name;
    g_ctx->CopyResource(g_stage, g_rt);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(g_ctx->Map(g_stage, 0, D3D11_MAP_READ, 0, &m))) return false;
    std::vector<uint8_t> px(static_cast<size_t>(cw) * ch * 4);
    for (int y = 0; y < ch; ++y) {
        const uint8_t* s = static_cast<const uint8_t*>(m.pData) + static_cast<size_t>(y) * m.RowPitch;
        uint8_t* d = px.data() + static_cast<size_t>(y) * cw * 4;
        for (int x = 0; x < cw; ++x) {
            d[x * 4 + 0] = s[x * 4 + 2];
            d[x * 4 + 1] = s[x * 4 + 1];
            d[x * 4 + 2] = s[x * 4 + 0];
            d[x * 4 + 3] = 255;
        }
    }
    g_ctx->Unmap(g_stage, 0);
    IWICImagingFactory* f = nullptr;
    IWICStream* st = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* fr = nullptr;
    bool ok = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)));
    ok = ok && SUCCEEDED(f->CreateStream(&st));
    ok = ok && SUCCEEDED(st->InitializeFromFilename(sc::Wide(path).c_str(), GENERIC_WRITE));
    ok = ok && SUCCEEDED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc));
    ok = ok && SUCCEEDED(enc->Initialize(st, WICBitmapEncoderNoCache));
    ok = ok && SUCCEEDED(enc->CreateNewFrame(&fr, nullptr));
    ok = ok && SUCCEEDED(fr->Initialize(nullptr));
    ok = ok && SUCCEEDED(fr->SetSize(static_cast<UINT>(cw), static_cast<UINT>(ch)));
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    ok = ok && SUCCEEDED(fr->SetPixelFormat(&fmt));
    ok = ok && SUCCEEDED(fr->WritePixels(static_cast<UINT>(ch), static_cast<UINT>(cw) * 4, static_cast<UINT>(px.size()), px.data()));
    ok = ok && SUCCEEDED(fr->Commit()) && SUCCEEDED(enc->Commit());
    if (fr) fr->Release();
    if (enc) enc->Release();
    if (st) st->Release();
    if (f) f->Release();
    std::printf("%s %s (%dx%d)\n", ok ? "saved" : "FAILED", path.c_str(), cw, ch);
    if (ok) g_written.push_back(name);
    if (ok && g_dumpItems) DumpItems(path, cw, ch);
    return ok;
}

// ------------------------------------------------------------------ helpers
std::string ScaleTag(float s) {
    char b[16];
    std::snprintf(b, sizeof(b), "%.2f", static_cast<double>(s));
    std::string t = b;
    if (t.size() > 3 && t.back() == '0') t.pop_back();
    return t;
}
int Px(float v) { return static_cast<int>(std::lround(v * g_scale)); }

ImGuiWindow* ContentWindow() {
    ImGuiContext& g = *ImGui::GetCurrentContext();
    for (ImGuiWindow* w : g.Windows) {
        if (!w->Name || !std::strstr(w->Name, "sc_main")) continue;
        const char* c = std::strstr(w->Name, "/##content_");
        if (c && !std::strchr(c + 1, '/')) return w;   // the content child itself, not a card inside it
    }
    return nullptr;
}

void SetMode(harness::Mp m) {
    if (m == g_mpMode) return;
    g_mpMode = m;
    harness::SetMp(m);
    // UI caches (status strip 0.25 s, overview snapshot 0.25 s, unit count 2 s) are keyed on wall time.
    Sleep(2100);
}

// Lays the main window out at (0,0) with the given size. The render target is 16 px taller (the shell clamps
// the window to display - 16) and wide enough that the status pill (top-right of the display) sits outside
// the cropped window area, so it can stay enabled like in game.
void Layout(int w, int h) {
    SetTarget(w + 16 + Px(480), h + 16);
    sc::ui::detail::ResetLayout();
    sc::cfg::SetFloat("ui.x", 0.0f);
    sc::cfg::SetFloat("ui.y", 0.0f);
    sc::cfg::SetFloat("ui.w", static_cast<float>(w));
    sc::cfg::SetFloat("ui.h", static_cast<float>(h));
}

std::string PageFile(const char* page, const char* suffix) {
    std::string n = page;
    if (g_mpMode != harness::Mp::Solo) n += "_host";
    n += "_" + ScaleTag(g_scale);
    if (suffix && *suffix) n += std::string("_") + suffix;
    return n + ".png";
}

// Renders one page. tall: grow the window until the content area needs no scrolling.
void Click(ImVec2 p) {
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(p.x, p.y);
    Frame();
    io.AddMouseButtonEvent(0, true);
    Frame();
    io.AddMouseButtonEvent(0, false);
    Frame();
    io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    Frames(2);
}

// One-time page preparation so editors that need a selection show content.
void PreparePage(const char* page, int w, int h) {
    static bool militaryDone = false;
    if (std::strcmp(page, "military") == 0 && !militaryDone) {
        // Select the first unit row (its Selectable label is the numeric unit id).
        for (const Item& it : g_items) {
            if (it.label.empty() || it.label.find_first_not_of("0123456789") != std::string::npos) continue;
            const ImVec2 c = it.bb.GetCenter();
            if (c.x <= 0 || c.y <= 0 || c.x >= w || c.y >= h) continue;
            Click(ImVec2(it.bb.Min.x + 8.0f, c.y));
            militaryDone = true;
            break;
        }
    }
}

void RenderPage(const char* page, int w, int h, bool tall, const char* suffix) {
    harness::g_menu = true;
    sc::ui::detail::SetPillEnabled(true);
    Layout(w, h);
    sc::ui::detail::Navigate(page);
    Frames(24);
    PreparePage(page, w, h);
    if (tall) {
        for (int pass = 0; pass < 4; ++pass) {
            ImGuiWindow* cw = ContentWindow();
            if (!cw) break;
            const int hdr = static_cast<int>(std::round(cw->Pos.y));   // header height (main window sits at y = 0)
            const int need = hdr + 1 + static_cast<int>(std::ceil(cw->ContentSize.y + cw->WindowPadding.y * 2.0f)) + 2;
            if (need <= h) break;
            h = std::min(need, 16000);
            Layout(w, h);
            Frames(12);
        }
    }
    Save(PageFile(page, suffix), w, h);
}

void RenderPill(const char* state) {
    harness::g_menu = false;
    sc::ui::detail::SetPillEnabled(true);
    sc::ui::detail::ResetLayout();
    SetTarget(Px(420), Px(62));
    Frames(8);
    Save(std::string("pill_") + state + "_" + ScaleTag(g_scale) + ".png");
    harness::g_menu = true;
}

void RenderToasts() {
    harness::g_menu = false;
    sc::ui::detail::SetPillEnabled(false);
    SetTarget(Px(400), Px(430));
    harness::g_menu = false;
    Frames(300);   // let any toast from earlier work expire (4 s of frame time)
    sc::ui::Toast(sc::ui::ToastKind::Info, "Signatures reloaded from sigs.ini (140 entries)");
    sc::ui::Toast(sc::ui::ToastKind::Success, "Treasury of United States set to $20.76B");
    sc::ui::Toast(sc::ui::ToastKind::Warning, "Rook is running a different game build (12.1.1371). Edits are paused until every player matches.");
    sc::ui::Toast(sc::ui::ToastKind::Error, "Annex refused: set_hex_owner did not resolve");
    Frames(40);
    Save("toasts_" + ScaleTag(g_scale) + ".png");
    Frames(300);
    harness::g_menu = true;
}

// Opens the confirmation popup of the w::DangerButton labelled 'label' (its ID seed is captured by the
// test-engine hook when the button is submitted) and renders it over the page.
void RenderConfirm(const char* page, const char* label, const std::string& file) {
    harness::g_menu = true;
    sc::ui::detail::SetPillEnabled(true);
    const int w = Px(1040), h = Px(680);
    Layout(w, h);
    sc::ui::detail::Navigate(page);
    g_labelSeeds.clear();
    g_seekLabel = label;
    Frames(6);
    g_seekLabel.clear();
    ImGuiID seed = 0;
    for (const LabelSeed& l : g_labelSeeds)
        if (l.label == label) seed = l.seed;
    if (!seed) {
        std::printf("FAILED could not find button '%s' on page %s\n", label, page);
        return;
    }
    g_preUi = [seed] { ImGui::OpenPopupEx(ImHashStr("##confirm", 0, seed), ImGuiPopupFlags_None); };
    Frames(12);
    Save(file, w, h);
    g_preUi = [] {
        ImGuiContext& g = *ImGui::GetCurrentContext();
        if (g.OpenPopupStack.Size > 0) ImGui::ClosePopupToLevel(0, false);
    };
    Frames(4);
}

// ------------------------------------------------------------------ fake data the real core holds
uint32_t HashStr(const std::string& s) { return static_cast<uint32_t>(sc::Fnv1a(s.data(), s.size())); }

void FakeResolveSignatures() {
    const sc::mem::Module& m = sc::mem::Game();
    const uintptr_t text = m.textBegin ? m.textBegin : m.base + 0x1000;
    const size_t textSize = m.textEnd > m.textBegin + 0x1000 ? m.textEnd - m.textBegin - 0x100 : 0x1000;
    for (sc::sigs::Sig& s : sc::sigs::All()) {
        const uint32_t h = HashStr(s.name);
        s.error.clear();
        if (s.pattern.empty() && s.manualRva) {
            s.status = sc::sigs::Status::Manual;
            s.result = s.isValue ? s.manualRva : m.base + s.manualRva;
            s.matchAt = 0;
            s.matches = 0;
            s.resolveMs = 0.0;
            continue;
        }
        uint64_t v = 0;
        const char* tag = s.isValue ? "value 0x" : "RVA 0x";
        if (const char* p = std::strstr(s.desc.c_str(), tag)) v = std::strtoull(p + std::strlen(tag), nullptr, 16);
        if (!s.isValue && !v) v = 0x400000 + (h % 0x1000000);
        s.status = sc::sigs::Status::Ok;
        s.result = s.isValue ? v : m.base + v;
        s.matchAt = (text + (h % textSize)) & ~uintptr_t(0xF);   // real bytes for the hex preview
        s.matches = 1;
        s.resolveMs = 0.15 + (h % 340) / 100.0;
    }
}

void WriteLog() {
    SC_INFO("core", "Paradox 1.1.0 attached to SupremeRuler2030.exe (pid 18244)");
    SC_INFO("core", "game build 12.1.1376 (v1348, PE timestamp 0x6B09C8BC)");
    SC_DEBUG("cfg", "loaded Paradox.ini (23 keys)");
    SC_INFO("sigs", "loaded 140 signatures from sigs.ini");
    SC_DEBUG("sigs", "resolve pass 1: 138 ok, 2 manual, 0 failed in 41.7 ms");
    SC_WARN("sigs", "product_off_capacity uses a manual value (0xC); verify after a game patch");
    SC_WARN("sigs", "peer_off_ack uses a manual value (0xC); verify after a game patch");
    SC_INFO("hooks", "MinHook ready, 9 hooks installed");
    SC_INFO("game", "lockstep command injection available (cmd_create/cmd_submit/cmd_execute)");
    SC_INFO("game", "field tables: 5 sections, 194 fields");
    SC_INFO("overlay", "D3D11 swapchain hooked (2560x1600, DXGI_FORMAT_R8G8B8A8_UNORM)");
    SC_INFO("ui", "DPI scale 1.25 from monitor");
    SC_INFO("steam", "steam_api64.dll ready, persona thefarawaydev");
    SC_ERROR("steam", "SteamNetworkingMessages: AcceptSessionWithUser failed for 76561198093355120 (no session)");
    SC_INFO("sync", "lockstep watchdog every 60 game minutes");
    SC_INFO("game", "scenario loaded: 1914 - The Great War (44 regions, 312 units)");
    for (int i = 0; i < 18; ++i) SC_DEBUG("sync", "checkpoint %d: 6 sections hashed in %.2f ms", 25700 + i, 1.8 + (i % 5) * 0.37);
    SC_INFO("sync", "edit #1 applied: Set United States treasury to $10.76B");
    SC_WARN("game", "unit 100312 has no valid design (id 0); skipped");
    SC_INFO("sync", "edit #2 applied: Completed Wireless Telegraphy for United States");
    SC_ERROR("game", "SetHexOwner(712, 301) refused: hex is water");
    SC_WARN("sync", "Rook ping above 250 ms for 30 s");
    SC_INFO("ui", "page Military opened");
    SC_ERROR("sync", "checkpoint 25720 differs from Elena_K: Countries entry 21 (Aden Protectorate)");
    SC_INFO("sync", "auto-repair queued for 1 entry");
    for (int i = 0; i < 12; ++i)
        SC_DEBUG("steam", "heartbeat from 7656119801182946%d, rtt %d ms", i % 10, 30 + (i * 7) % 40);
    SC_INFO("sync", "repair applied on every PC, checkpoint 25721 in sync");
    SC_WARN("ui", "font scale 1.25 rebuilt the atlas twice in one frame");
    SC_INFO("core", "session time 00:42:17, 27 edits applied");
}

std::vector<int32_t> g_plantInts;
std::vector<double>  g_plantDbls;

void SeedScanner() {
    using namespace sc::ui;
    g_plantInts.assign(4096, 1);
    g_plantDbls.assign(256, 3.0);
    PageState& ps = St();
    for (int i = 0; i < 37; ++i) g_plantInts[static_cast<size_t>(i * 7 + 1)] = 1076000;
    ps.type = static_cast<int>(VType::I32);
    ps.firstMode = static_cast<int>(FirstMode::Exact);
    std::snprintf(ps.valA, sizeof ps.valA, "1,076,000");
    StartScan(ps, true);
    for (int i = 0; i < 4000 && Wk().running.load(); ++i) {
        Frame();
        Sleep(5);
    }
    Frames(3);
    g_plantDbls[77] = 1.076e10;
    AddWatch(ps, reinterpret_cast<uintptr_t>(&g_plantInts[1]), VType::I32, "Treasury (millions)");
    AddWatch(ps, reinterpret_cast<uintptr_t>(&g_plantDbls[77]), VType::F64, "United States treasury");
    AddWatch(ps, reinterpret_cast<uintptr_t>(&g_plantDbls[78]), VType::F64, "Oil reserves");
    AddWatch(ps, sc::mem::Game().dataBegin + 0x40, VType::I32, nullptr);
    if (ps.watch.size() >= 3) {
        ps.watch[2].frozen = true;
        ps.watch[2].frozenRaw = ToRaw(2.5e6);
    }
    ps.selected = 2;
    if (ps.cur) std::printf("scanner seeded: %zu results\n", ps.cur->results.count);
    else std::printf("scanner seed FAILED (no results)\n");
}

// ------------------------------------------------------------------ per-scale session
struct Options {
    std::vector<float> scales;
    std::string        page;          // empty = all
    bool               tall = false;
    int                sizeW = 0, sizeH = 0;   // logical px at 1.0 (0 = default)
    bool               sizeGiven = false;
    harness::Mp        mp = harness::Mp::Solo;
    bool               all = false;
    bool               extras = true;
};

bool g_scannerSeeded = false;

void BeginScale(float s) {
    g_scale = s;
    harness::SetDpi(s);
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().LogFilename = nullptr;
    ImGui::GetCurrentContext()->TestEngineHookItems = true;
    sc::cfg::SetFloat("ui.scale", 1.0f);
    sc::ui::Init();
    ImGui_ImplDX11_Init(g_dev, g_ctx);
    ImGui::GetIO().AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    SetTarget(Px(1040) + 16, Px(680) + 16);
    Frames(3);
    if (!g_scannerSeeded) {
        g_scannerSeeded = true;
        sc::ui::detail::Navigate("scanner");
        SeedScanner();
        harness::g_menu = false;   // let the scan / watch-list toasts expire before any capture
        Frames(300);
        harness::g_menu = true;
    }
}
void EndScale() {
    ImGui_ImplDX11_Shutdown();
    ImGui::DestroyContext();
}

void RenderPages(const Options& o, harness::Mp mp, bool tall, int w, int h, const char* suffix, const char* onlyPage = nullptr) {
    SetMode(mp);
    for (const char* p : kPages) {
        if (!o.page.empty() && o.page != p) continue;
        if (onlyPage && std::strcmp(onlyPage, p) != 0) continue;
        RenderPage(p, w, h, tall, suffix);
    }
}

void RenderExtras() {
    SetMode(harness::Mp::Solo);
    RenderConfirm("settings", "Unload Paradox", "unload_dialog_" + ScaleTag(g_scale) + ".png");
    RenderPill("solo");
    RenderToasts();
    SetMode(harness::Mp::HostClean);
    RenderPill("host");
    SetMode(harness::Mp::Host);
    RenderPill("desync");
    SetMode(harness::Mp::Solo);
}

void RunAll(const Options& o) {
    for (float s : {1.0f, 1.25f}) {
        BeginScale(s);
        const int w = Px(1040), h = Px(680);
        RenderPages(o, harness::Mp::Solo, false, w, h, "");
        if (s == 1.25f) {
            RenderPages(o, harness::Mp::Solo, true, w, h, "tall");
            RenderPages(o, harness::Mp::Solo, false, Px(760), Px(480), "min");
        }
        for (const char* p : {"multiplayer", "overview"}) {
            RenderPages(o, harness::Mp::Host, false, w, h, "", p);
            if (s == 1.25f) RenderPages(o, harness::Mp::Host, true, w, h, "tall", p);
        }
        RenderExtras();
        EndScale();
    }
}

void RunOne(const Options& o) {
    for (float s : o.scales) {
        BeginScale(s);
        int w = Px(1040), h = Px(680);
        std::string suffix = o.tall ? "tall" : "";
        if (o.sizeGiven) {
            w = Px(static_cast<float>(o.sizeW));
            h = Px(static_cast<float>(o.sizeH));
            char b[32];
            std::snprintf(b, sizeof(b), "%dx%d", o.sizeW, o.sizeH);
            suffix = (o.sizeW == 760 && o.sizeH == 480) ? "min" : b;
            if (o.tall) suffix += "_tall";
        }
        RenderPages(o, o.mp, o.tall, w, h, suffix.c_str());
        if (o.page.empty() && o.extras) RenderExtras();
        EndScale();
    }
}

std::string RootDir() {
    if (const char* e = std::getenv("PARADOX_ROOT"); e && *e) return e;
    std::string f = __FILE__;   // <root>/tools/uiharness/harness.cpp (absolute: build.bat passes absolute paths)
    for (char& c : f)
        if (c == '\\') c = '/';
    for (int i = 0; i < 3; ++i) {
        const size_t p = f.find_last_of('/');
        if (p == std::string::npos) return ".";
        f.resize(p);
    }
    return f;
}

void Usage() {
    std::printf(
        "usage: harness.exe <outdir> [--scale 1.0|1.25] [--size WxH] [--page <id>] [--tall] [--mp host|solo] [--items] [--no-extras]\n"
        "       harness.exe <outdir> --all [--items]\n"
        "  --size WxH  window size in logical px at scale 1.0 (multiplied by --scale), e.g. 760x480 = minimum size\n"
        "  --tall      grow the window until the page content needs no scrolling (suffix _tall)\n"
        "  --mp host   Host with 3 peers and one open divergence (files get a _host tag)\n"
        "  --items     also write <png>.items.tsv with the screen rect + label of every ImGui item\n"
        "  --all       every page at 1.0 and 1.25, tall + min size at 1.25, host variants, pill/toasts/unload\n"
        "pages:");
    for (const char* p : kPages) std::printf(" %s", p);
    std::printf("\n");
}
} // namespace

int main(int argc, char** argv) {
    if (argc < 2 || argv[1][0] == '-') {
        Usage();
        return 2;
    }
    Options o;
    g_out = argv[1];
    for (int i = 2; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "--scale") o.scales.push_back(static_cast<float>(std::atof(next().c_str())));
        else if (a == "--size") {
            const std::string v = next();
            if (std::sscanf(v.c_str(), "%dx%d", &o.sizeW, &o.sizeH) == 2 && o.sizeW > 0 && o.sizeH > 0) o.sizeGiven = true;
            else { std::printf("bad --size '%s'\n", v.c_str()); return 2; }
        } else if (a == "--page") o.page = next();
        else if (a == "--tall") o.tall = true;
        else if (a == "--mp") o.mp = next() == "host" ? harness::Mp::Host : harness::Mp::Solo;
        else if (a == "--all") o.all = true;
        else if (a == "--items") g_dumpItems = true;
        else if (a == "--no-extras") o.extras = false;
        else { std::printf("unknown option '%s'\n", a.c_str()); Usage(); return 2; }
    }
    if (!o.page.empty() && std::none_of(std::begin(kPages), std::end(kPages), [&](const char* p) { return o.page == p; })) {
        std::printf("unknown page '%s'\n", o.page.c_str());
        Usage();
        return 2;
    }
    if (o.scales.empty()) o.scales.push_back(1.25f);
    CreateDirectoryW(sc::Wide(g_out).c_str(), nullptr);

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    sc::paths::SetModule(GetModuleHandleW(nullptr));
    sc::log::Init(sc::Wide(g_out + "/harness.log"));
    DeleteFileW(sc::Wide(g_out + "/harness.ini").c_str());
    sc::cfg::Load(sc::Wide(g_out + "/harness.ini"));

    // Work on a copy of data/sigs.ini so nothing the UI might save touches the project file.
    const std::string root = RootDir();
    const std::wstring sigCopy = sc::Wide(g_out + "/sigs.ini");
    if (!CopyFileW(sc::Wide(root + "/data/sigs.ini").c_str(), sigCopy.c_str(), FALSE))
        std::printf("warning: could not copy %s/data/sigs.ini (set PARADOX_ROOT)\n", root.c_str());
    sc::sigs::LoadFile(sigCopy);
    FakeResolveSignatures();
    WriteLog();

    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &g_dev, nullptr, &g_ctx))) {
        std::printf("D3D11 WARP device creation failed\n");
        return 1;
    }
    harness::SetMp(harness::Mp::Solo);

    if (o.all) RunAll(o);
    else {
        g_mpMode = o.mp;
        harness::SetMp(o.mp);
        RunOne(o);
    }

    sc::ui::Shutdown();
    std::printf("done: %zu PNGs in %s\n", g_written.size(), g_out.c_str());
    return 0;
}
