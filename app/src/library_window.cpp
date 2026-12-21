// The library shell, laid out on the kit's 4 px grid (docs/platform/mockup, #library):
//
//   two panels floating on the backdrop, a gap between them (w::ShellFor):
//
//   | sidebar: brand        |   | page: Library grid / game page / Updates / Settings   |
//   |          pages        |   |       (the game page has a strip on top: Back)        |
//   |          status, credit |   |                                                     |
//
// The sidebar collapses to icons below 1000 px so the game page keeps the trainer's row layout
// at the minimum window size.
#include "library_window.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>

#include "core/model.h"
#include "imgui_internal.h"
#include "kit/kit.h"

#ifndef PARADOX_APP_VERSION
#define PARADOX_APP_VERSION "0.1.0"
#endif

namespace paradox::app {
namespace w = ui::w;
namespace th = ui::theme;

namespace {

const ImVec4 kWhite(1, 1, 1, 1);

float SmallPx() { return w::FontPx(th::F().smallText); }

float WrappedH(ImFont* f, const std::string& text, float width)
{
    if (text.empty()) return 0.0f;
    return f->CalcTextSizeA(w::FontPx(f), FLT_MAX, width, text.c_str()).y;
}

void DrawWrapped(ImDrawList* dl, ImFont* f, ImVec2 pos, ImVec4 color, const std::string& text, float width)
{
    dl->AddText(f, w::FontPx(f), ImVec2(std::round(pos.x), std::round(pos.y)), w::Col(color), text.c_str(), nullptr, width);
}

// A wrapped paragraph as an item.
void Paragraph(const std::string& text, ImVec4 color, ImFont* f = nullptr)
{
    if (!f) f = th::F().body;
    const float iw = ImGui::GetContentRegionAvail().x;
    const float h = WrappedH(f, text, iw);
    DrawWrapped(ImGui::GetWindowDrawList(), f, ImGui::GetCursorScreenPos(), color, text, iw);
    ImGui::Dummy(ImVec2(iw, h));
}

ImVec4 Hsl(float h, float s, float l)
{
    auto f = [&](float n) {
        const float k = std::fmod(n + h / 30.0f, 12.0f);
        const float a = s * std::min(l, 1.0f - l);
        return l - a * std::max(-1.0f, std::min({k - 3.0f, 9.0f - k, 1.0f}));
    };
    return ImVec4(f(0), f(8), f(4), 1.0f);
}

// Placeholder hues: a small set that sits well on navy (blues, teal, violet, a warm accent).
float HueOf(const std::string& id)
{
    static constexpr float kHues[] = {212, 192, 236, 168, 262, 28, 200, 286, 150, 222};
    uint32_t h = 2166136261u;
    for (char c : id) h = (h ^ static_cast<uint8_t>(c)) * 16777619u;
    h ^= h >> 13;
    return kHues[h % (sizeof(kHues) / sizeof(kHues[0]))];
}

// "SR" for "Supreme Ruler 2030", "HT" for "Harbor Tycoon", "PA" for "Paradox".
std::string Initials(const std::string& name)
{
    std::string out;
    bool start = true;
    for (char c : name) {
        const bool alnum = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        if (alnum && start && !(c >= '0' && c <= '9')) out.push_back(static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c));
        start = !alnum;
        if (out.size() == 2) break;
    }
    if (out.size() == 1) {
        for (size_t i = 0; i < name.size(); ++i)
            if (name[i] >= 'a' && name[i] <= 'z' && i > 0) {
                out.push_back(static_cast<char>(name[i] - 32));
                break;
            }
    }
    return out.empty() ? std::string("?") : out;
}

ImVec4 ToneColor(BadgeTone t)
{
    switch (t) {
    case BadgeTone::Good: return th::Good();
    case BadgeTone::Warn: return th::Warn();
    case BadgeTone::Info: return th::Info();
    case BadgeTone::Muted: return th::TextMuted();
    }
    return th::TextMuted();
}

std::string MultiplayerText(const std::string& m)
{
    if (m == "plugin") return "Synced";
    if (m == "local") return "Works in co-op";
    if (m == "blocked") return "Single player";
    return m.empty() ? "-" : m;
}

std::string StoreText(const LibraryGame& g)
{
    if (g.entry.steam) return "Steam";
    if (!g.entry.epic.empty()) return "Epic Games";
    if (g.entry.gog) return "GOG";
    return "-";
}

// Key / value line inside a card.
void KeyValue(const char* key, const std::string& value, const std::string& tip = {})
{
    ImFont* sf = th::F().smallText;
    const float spx = SmallPx();
    const float iw = ImGui::GetContentRegionAvail().x;
    const float rowH = w::Px(28);
    const ImVec2 o = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float ty = std::floor(o.y + (rowH - spx) * 0.5f);
    dl->AddText(sf, spx, ImVec2(o.x, ty), w::Col(th::TextMuted()), key);
    const float kw = w::TextW(sf, key) + w::Px(16);
    bool clipped = false;
    const std::string t = w::EndEllipsis(sf, value.c_str(), iw - kw, &clipped);
    dl->AddText(sf, spx, ImVec2(std::round(o.x + iw - w::TextW(sf, t.c_str())), ty), w::Col(th::Text()), t.c_str());
    ImGui::Dummy(ImVec2(iw, rowH));
    if ((clipped || !tip.empty()) && ImGui::IsItemHovered()) w::Tooltip((tip.empty() ? value : tip).c_str());
}

}  // namespace

// ============================================================================ lifetime
LibraryWindow::LibraryWindow(LibraryOptions opt, TrainerWindow& trainer, LibraryPlatform platform)
    : opt_(std::move(opt)), trainer_(trainer), platform_(std::move(platform))
{
    if (opt_.catalogFile.empty()) opt_.catalogFile = defaultCatalogPath();
    reload();
    loadPlayTimes(playTimePath(opt_.settingsRoot), playTimes_);
    if (opt_.processes) watcher_ = std::make_unique<ProcessWatcher>(opt_.processes, opt_.processPollMs);
    updateRunning();

    // Updates of the app. The harness only draws a state it is given; a window looks for a
    // newer version once per run when the setting is on.
    version_ = parseVersion(PARADOX_APP_VERSION);
    if (opt_.harness) {
        UpdateStatus s;
        s.latest = version_;
        ++s.latest.patch;
        if (opt_.updateState == "checking") s.step = UpdateStep::Checking;
        else if (opt_.updateState == "current") s.step = UpdateStep::UpToDate;
        else if (opt_.updateState == "available") s.step = UpdateStep::Available;
        else if (opt_.updateState == "downloading") {
            s.step = UpdateStep::Downloading;
            s.total = 2200000;
            s.got = 1300000;
        } else if (opt_.updateState == "ready") s.step = UpdateStep::Ready;
        else if (opt_.updateState == "failed") {
            s.step = UpdateStep::Failed;
            s.message = "Could not reach the update server. Check your internet connection";
        }
        updater_.set(s);
        updateToldReady_ = true;
    } else if (platform_.updateOps.get && !opt_.noUpdate && version_.valid) {
        const std::filesystem::path dir = updatesDir(opt_.settingsRoot);
        failedUpdate_ = attemptedUpdate(dir, version_);
        if (const std::optional<PendingUpdate> p = pendingUpdate(dir, version_)) {
            UpdateStatus s;
            s.step = UpdateStep::Ready;
            s.latest = p->version;
            s.installer = p->installer;
            updater_.set(s);
        }
        if (settings_.autoUpdate) checkForUpdates(true);
    }
    if (opt_.updated && version_.valid) toast("Paradox was updated to version " + versionText(version_) + ".", 8.0);
}

LibraryWindow::~LibraryWindow()
{
    if (!opt_.harness && playTimes_.dirty()) savePlayTimes(playTimePath(opt_.settingsRoot), playTimes_);
}

void LibraryWindow::reload()
{
    catalogError_.clear();
    if (!loadCatalog(opt_.catalogFile, catalog_, &catalogError_)) catalog_.games.clear();
    settingsError_.clear();
    if (!loadAppSettings(appSettingsPath(opt_.settingsRoot), settings_, &settingsError_)) settings_ = AppSettings{};
    trainer_.setHotkeySounds(settings_.hotkeySounds);
    detected_ = detectInstalled(opt_.sources, manualGamesPath(opt_.settingsRoot));
    rebuild();
}

void LibraryWindow::rebuild()
{
    games_ = buildLibrary(catalog_, detected_, opt_.devArg || settings_.dev);
    favouritesFirst(games_, settings_.favourites);
    resolveCovers();
    // Match the running games again, quietly (a game that only became visible did not just start).
    processRevision_ = 0;
    runningKnown_ = false;
}

// A Steam game whose cover is not in the Steam client's cache: use the copy Paradox fetched
// earlier, or ask for it (once per run, only for installed games, only when the setting allows).
void LibraryWindow::resolveCovers()
{
    for (LibraryGame& g : games_) {
        if (!g.cover.empty() || !g.entry.steam) continue;
        const std::filesystem::path cached = coverCachePath(opt_.settingsRoot, *g.entry.steam);
        std::error_code ec;
        if (std::filesystem::is_regular_file(cached, ec)) g.cover = cached;
        else if (g.installed && settings_.downloadCovers && !opt_.harness) covers_.request(platform_.download, opt_.settingsRoot, *g.entry.steam);
    }
}

void LibraryWindow::pollCovers()
{
    const std::vector<int64_t> done = covers_.takeFinished();
    if (done.empty()) return;
    for (LibraryGame& g : games_) {
        if (!g.cover.empty() || !g.entry.steam) continue;
        for (int64_t app : done)
            if (app == *g.entry.steam) g.cover = coverCachePath(opt_.settingsRoot, app);
    }
}

const LibraryGame* LibraryWindow::current() const
{
    for (const LibraryGame& g : games_)
        if (g.entry.id == gameId_) return &g;
    return nullptr;
}

std::string LibraryWindow::windowTitle() const
{
    if (page_ == Page::Game) {
        if (const LibraryGame* g = current()) return "Paradox - " + g->entry.name;
        if (trainer_.hasFile()) return trainer_.windowTitle();
    }
    return "Paradox";
}

bool LibraryWindow::settled() const { return page_ != Page::Game || !trainer_.hasFile() || trainer_.settled(); }

bool LibraryWindow::takeAddGameRequest()
{
    const bool r = addGameRequested_;
    addGameRequested_ = false;
    return r;
}

bool LibraryWindow::takeQuitRequest()
{
    const bool r = quitRequested_;
    quitRequested_ = false;
    return r;
}

// ---------------------------------------------------------------- updates of the app
void LibraryWindow::checkForUpdates(bool download)
{
    if (!platform_.updateOps.get || opt_.noUpdate || updater_.busy()) return;
    updateError_.clear();
    lastUpdateCheck_ = std::chrono::steady_clock::now();
    // Only a copy the installer put here can replace itself; any other copy is told where the
    // new installer is.
    updater_.start(version_, updatesDir(opt_.settingsRoot), platform_.updateOps, download && opt_.installed);
}

void LibraryWindow::installUpdate()
{
    const UpdateStatus s = updater_.status();
    if (s.step != UpdateStep::Ready || !platform_.applyUpdate || updater_.busy()) return;
    markAttempted(updatesDir(opt_.settingsRoot), s.latest);
    const std::string err = platform_.applyUpdate(s.installer);
    if (!err.empty()) {
        updateError_ = "The update could not be started: " + err + ".";
        return;
    }
    quitRequested_ = true;   // the installer closes every other copy and waits for this one
}

void LibraryWindow::pollUpdate()
{
    if (updater_.busy()) return;
    const UpdateStatus s = updater_.status();
    // Paradox can stay open for days in the notification area: look again every six hours.
    const auto now = std::chrono::steady_clock::now();
    if (settings_.autoUpdate && s.step != UpdateStep::Ready && s.step != UpdateStep::Available && lastUpdateCheck_ != std::chrono::steady_clock::time_point{} &&
        now - lastUpdateCheck_ >= std::chrono::hours(6)) {
        checkForUpdates(true);
        return;
    }
    if (updateToldReady_ || s.step != UpdateStep::Ready) return;
    updateToldReady_ = true;
    if (page_ == Page::Updates) return;
    toast("Paradox " + versionText(s.latest) + (settings_.autoUpdate ? " is ready. It installs the next time Paradox starts." : " is ready. Open Updates to install it."), 8.0);
}

void LibraryWindow::setSearch(const std::string& text) { std::snprintf(search_, sizeof(search_), "%s", text.c_str()); }

void LibraryWindow::showPage(const std::string& page)
{
    if (page == "updates") page_ = Page::Updates;
    else if (page == "help") openHelp(helpGameId_);
    else if (page == "settings") page_ = Page::Settings;
    else if (page == "credits") page_ = Page::Credits;
    else page_ = Page::Library;
}

bool LibraryWindow::openGame(const std::string& id)
{
    const LibraryGame* g = nullptr;
    for (const LibraryGame& x : games_)
        if (x.entry.id == id) g = &x;
    if (!g) return false;
    gameId_ = id;
    page_ = Page::Game;
    if (g->hasTrainer()) {
        // Keep the running trainer when its own page is opened again.
        if (trainerGameId_ != id || !trainer_.hasFile() || trainer_.file() != g->cheatFile) {
            trainer_.open(g->cheatFile);
            trainerGameId_ = id;
        }
        syncChrome();
    }
    return true;
}

void LibraryWindow::openCheatFile(const std::filesystem::path& file)
{
    trainer_.open(file);
    trainerGameId_.clear();
    gameId_.clear();
    // A file that belongs to a library game opens that game's page.
    for (const LibraryGame& g : games_) {
        std::error_code ec;
        if (!g.cheatFile.empty() && std::filesystem::equivalent(g.cheatFile, file, ec)) {
            gameId_ = trainerGameId_ = g.entry.id;
            break;
        }
    }
    page_ = Page::Game;
    syncChrome();
}

void LibraryWindow::syncChrome()
{
    HeroChrome c;
    const LibraryGame* g = current();
    if (g && trainerGameId_ == g->entry.id) {
        const std::string id = g->entry.id;
        c.drawCover = [this, id](ImDrawList* dl, ImVec2 a, ImVec2 b) {
            if (const LibraryGame* x = current(); x && x->entry.id == id) drawCover(dl, *x, a, b, w::RadiusCard(), 0, w::Px(22));
        };
        c.drawBackdrop = [this, id](ImDrawList* dl, ImVec2 a, ImVec2 b) {
            if (const LibraryGame* x = current(); x && x->entry.id == id) drawBackdrop(dl, *x, a, b);
        };
        HeroChrome::Action playA;
        playA.id = "play";
        playA.label = "Play";
        playA.primary = true;
        playA.playIcon = true;
        const LaunchTarget t = launchTarget(*g);
        playA.enabled = t.kind != LaunchTarget::Kind::None;
        playA.tip = playA.enabled ? "Start the game through " + t.description + ". Paradox attaches when it is running."
                                  : std::string("Not installed: Paradox did not find this game in Steam, Epic Games or GOG. If it is installed "
                                                "somewhere else, add it with Add game in the library.");
        c.drawAfterBanner = [this](float width) { drawQuickStart(width); };
        c.drawSideCard = [this, id](float width) {
            if (const LibraryGame* x = current(); x && x->entry.id == id) drawPlayTimeCard(*x, width);
        };
        {
            HeroChrome::Action fav;
            fav.id = "favourite";
            fav.active = settings_.favourite(id);
            fav.label = fav.active ? "Remove from favorites" : "Add to favorites";
            if (!fav.active) fav.tip = "Favorites come first in your library.";
            c.actions.push_back(fav);
        }
        if (g->manual && g->source == InstallSource::Manual) {
            HeroChrome::Action rm;
            rm.id = "remove";
            rm.label = "Remove";
            rm.tip = "Remove this game from your library list. Nothing is deleted from disk.";
            c.actions.push_back(rm);
        }
        c.actions.push_back(playA);
        // The game by its name: a file name means nothing to most people.
        c.waitingHint = g->installed ? "Press Play to start " + g->entry.name + ", or start it yourself. Paradox connects to it as soon as it is running."
                                     : g->entry.name + " is not installed. Install it, then press Play. Paradox connects to it as soon as it is running.";
    }
    c.plain = !(opt_.devArg || settings_.dev);
    trainer_.setChrome(std::move(c));
}

void LibraryWindow::addGame(const std::filesystem::path& exe)
{
    const ManualGame m = manualGameFor(catalog_, exe);
    std::vector<ManualGame> list;
    std::string err;
    const std::filesystem::path file = manualGamesPath(opt_.settingsRoot);
    if (!loadManualGames(file, list, &err)) {
        toast_ = "Cannot add the game: " + err;
    } else {
        addManualGame(list, m);
        if (!saveManualGames(file, list, &err)) toast_ = "Cannot save your games: " + err;
        else toast_ = catalog_.find(m.id) ? "Added " + m.name + " to the library." : "Added " + m.name + ". Paradox has no trainer for it yet.";
    }
    toastUntil_ = ImGui::GetTime() + 6.0;
    detected_ = detectInstalled(opt_.sources, file);
    rebuild();
    updateRunning();
    if (page_ == Page::Game) syncChrome();
}

void LibraryWindow::setDev(bool on)
{
    settings_.dev = on;
    saveSettings();
    rebuild();
    updateRunning();
}

void LibraryWindow::play(const LibraryGame& g)
{
    const LaunchTarget t = launchTarget(g);
    if (t.kind == LaunchTarget::Kind::None) return;
    std::string err;
    if (opt_.harness) err = "the render harness does not start games";
    else if (platform_.launch) err = platform_.launch(t);
    toast_ = err.empty() ? "Starting " + g.entry.name + " through " + t.description + "..." : "Could not start the game: " + err;
    toastUntil_ = ImGui::GetTime() + 6.0;
}

const Texture* LibraryWindow::texture(const std::filesystem::path& p, bool blurred)
{
    if (p.empty() || !platform_.loadTexture) return nullptr;
    const auto key = std::make_pair(p.wstring(), blurred);
    auto it = textures_.find(key);
    if (it == textures_.end()) it = textures_.emplace(key, platform_.loadTexture(p, blurred)).first;
    return it->second ? &*it->second : nullptr;
}

// ============================================================================ covers
void LibraryWindow::drawCover(ImDrawList* dl, const LibraryGame& g, ImVec2 a, ImVec2 b, float rounding, ImDrawFlags corners, float reflect)
{
    const float cw = b.x - a.x, ch = b.y - a.y;
    if (const Texture* t = texture(g.cover, false); t && t->width > 0 && t->height > 0) {
        // Fill the box, cropping the image (centre) to its aspect ratio.
        const float boxAspect = cw / ch, imgAspect = static_cast<float>(t->width) / static_cast<float>(t->height);
        ImVec2 uv0(0, 0), uv1(1, 1);
        if (imgAspect > boxAspect) {
            const float f = boxAspect / imgAspect;
            uv0.x = (1 - f) * 0.5f;
            uv1.x = 1 - uv0.x;
        } else {
            const float f = imgAspect / boxAspect;
            uv0.y = (1 - f) * 0.5f;
            uv1.y = 1 - uv0.y;
        }
        dl->AddImageRounded(t->id, a, b, uv0, uv1, w::Col(kWhite), rounding, corners);
        if (reflect > 0.0f) w::Reflection(dl, t->id, a, b, uv0, uv1, rounding, reflect);
        return;
    }
    // Placeholder: a diagonal gradient in the game's own hue with its initials.
    const float hue = HueOf(g.entry.id);
    const int v0 = dl->VtxBuffer.Size;
    dl->AddRectFilled(a, b, IM_COL32_WHITE, rounding, corners);
    ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, v0, dl->VtxBuffer.Size, a, b, w::Col(Hsl(hue, 0.42f, 0.36f)), w::Col(Hsl(hue, 0.45f, 0.13f)));
    dl->AddRect(a, b, w::Col(w::Alpha(kWhite, 0.06f)), rounding, corners);
    ImFont* f = cw >= w::Px(110) ? th::F().display : th::F().title;
    const std::string ini = Initials(g.entry.name);
    const float px = w::FontPx(f);
    const float tw = w::TextW(f, ini.c_str());
    dl->AddText(f, px, ImVec2(std::round(a.x + (cw - tw) * 0.5f), std::round(a.y + (ch - px) * 0.5f)), w::Col(w::Alpha(kWhite, 0.86f)), ini.c_str());
    if (reflect > 0.0f) {
        // The tile's own colour, mirrored: its lower edge fading out.
        const float gap = w::Px(2);
        w::GradientRect(dl, ImVec2(a.x, b.y + gap), ImVec2(b.x, b.y + gap + reflect), rounding, w::Col(w::Alpha(Hsl(hue, 0.45f, 0.16f), 0.30f)),
                        w::Col(w::Alpha(Hsl(hue, 0.45f, 0.16f), 0.0f)), true, ImDrawFlags_RoundCornersTop);
    }
}

void LibraryWindow::drawBackdrop(ImDrawList* dl, const LibraryGame& g, ImVec2 a, ImVec2 b)
{
    // The game's art across the whole page (a: page top-left, b: bottom-right), strongest at the
    // top and fading into the navy background, with a navy veil on the left for the title. The
    // glass panels of the page sit on it.
    const float W = b.x - a.x, H = b.y - a.y;
    const float artH = std::round(std::min(H, std::max(w::Px(420), H * 0.72f)));
    const ImVec2 fb(b.x, a.y + artH);
    if (const Texture* t = texture(g.cover, true); t && t->width > 0) {
        // The tiny copy, stretched, looks blurred. Crop it to the band's aspect ratio (upper part).
        const float bandAspect = W / std::max(1.0f, artH);
        const float imgAspect = static_cast<float>(t->width) / static_cast<float>(t->height);
        const float f = std::min(1.0f, imgAspect / bandAspect);
        const float v0 = 0.08f, v1 = std::min(1.0f, v0 + f);
        const float hx = 0.5f / static_cast<float>(t->width);
        const int iv = dl->VtxBuffer.Size;
        dl->AddImage(t->id, a, fb, ImVec2(hx, v0), ImVec2(1 - hx, v1), w::Col(w::Alpha(kWhite, 0.85f)));
        // The lower vertices go transparent: the art melts into the window's backdrop.
        for (int i = iv; i < dl->VtxBuffer.Size; ++i)
            if (dl->VtxBuffer[i].pos.y > a.y + artH * 0.5f) dl->VtxBuffer[i].col &= ~IM_COL32_A_MASK;
    } else {
        // No cover: the game's hue, as on its placeholder cover.
        const float hue = HueOf(g.entry.id);
        w::GradientRect(dl, a, fb, 0.0f, w::Col(w::Alpha(Hsl(hue, 0.55f, 0.42f), 0.55f)), w::Col(w::Alpha(Hsl(hue, 0.55f, 0.30f), 0.0f)), true);
    }
    // Veil behind the title: heavier on the left, gone at the bottom, where the backdrop takes over.
    const ImU32 none = w::Col(w::Alpha(th::Bg(), 0.0f));
    dl->AddRectFilledMultiColor(a, fb, w::Col(w::Alpha(th::Bg(), 0.50f)), w::Col(w::Alpha(th::Bg(), 0.10f)), none, none);
    // The art fades out toward the panel's top and left edges, so the game
    // panel grows out of the app's own surfaces instead of meeting them at a hard edge. Two
    // gradients each, a long faint one and a short strong one, for a soft falloff.
    {
        const ImVec4 chrome = th::BgLift();
        const ImU32 clear = w::Col(w::Alpha(chrome, 0.0f));
        const float steps[2][2] = {{w::Px(160), 0.55f}, {w::Px(56), 0.88f}};
        for (const auto& st : steps) {
            const ImU32 edge = w::Col(w::Alpha(chrome, st[1]));
            dl->AddRectFilledMultiColor(a, ImVec2(b.x, std::min(b.y, a.y + st[0])), edge, edge, clear, clear);   // at the top
            dl->AddRectFilledMultiColor(a, ImVec2(std::min(b.x, a.x + st[0]), b.y), edge, clear, clear, edge);   // on the left
        }
    }
    w::PageGrid(dl, a, b, w::Px(32), ImVec2(b.x - w::Px(160), a.y));
    w::GridSparks(dl, a, b, w::Px(32), ImVec2(b.x - w::Px(160), a.y));
}

// ============================================================================ frame
void LibraryWindow::draw()
{
    updateRunning();
    trackPlayTime();
    if (!favouriteFlip_.empty()) {
        const std::string id = std::move(favouriteFlip_);
        favouriteFlip_.clear();
        setFavourite(id, !settings_.favourite(id));
    }
    pollPlugin();
    pollCovers();
    pollUpdate();
    bumpNotice();
    // Actions the trainer's header asked for on the last frame.
    if (const std::string a = trainer_.takeHeroAction(); !a.empty()) {
        if (const LibraryGame* g = current()) {
            if (a == "help") {
                openHelp(g->entry.id);
            } else if (a == "favourite") {
                setFavourite(g->entry.id, !settings_.favourite(g->entry.id));
            } else if (a == "play") {
                play(*g);
            } else if (a == "remove") {
                std::vector<ManualGame> list;
                const std::filesystem::path file = manualGamesPath(opt_.settingsRoot);
                if (loadManualGames(file, list)) {
                    std::erase_if(list, [&](const ManualGame& m) { return m.id == g->entry.id; });
                    saveManualGames(file, list);
                }
                const std::string name = g->entry.name;
                detected_ = detectInstalled(opt_.sources, file);
                rebuild();
                toast_ = "Removed " + name + " from your games.";
                toastUntil_ = ImGui::GetTime() + 6.0;
                if (!current()) page_ = Page::Library;
                else syncChrome();
            }
        }
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::Begin("##library", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar(3);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(w::GapSm(), 0.0f));
    handleShortcuts();

    const float W = vp->Size.x, H = vp->Size.y;
    // Two panels float on the backdrop: the sidebar and the page.
    const w::Shell sh = w::ShellFor(vp->Pos, vp->Size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    w::ShellBackdrop(dl, vp->Pos, ImVec2(vp->Pos.x + W, vp->Pos.y + H), sh);
    w::ShellPanel(dl, sh.sideA, sh.sideB);
    w::ShellPanel(dl, sh.mainA, sh.mainB);
    // The game page has a strip along its top with the way back.
    const float headH = page_ == Page::Game ? w::Px(52) : 0.0f;
    const ImVec2 pageA(sh.mainA.x, sh.mainA.y + headH), pageB = sh.mainB;

    // The grid under every page (the game page draws it over its art), glowing from the top right,
    // with a few small lights running along its lines.
    {
        const ImVec2 glow(pageB.x - w::Px(160), pageA.y);
        w::PageGrid(dl, pageA, pageB, w::Px(32), glow);
        w::GridSparks(dl, pageA, pageB, w::Px(32), glow);
    }
    drawSidebar(sh);
    // A short fade and rise when the page changes (not in the render harness, which shoots the
    // first frames).
    if (page_ != shownPage_ || pageShownAt_ < 0) {
        shownPage_ = page_;
        pageShownAt_ = ImGui::GetTime();
    }
    float enter = 1.0f;
    if (!opt_.harness) enter = std::clamp(static_cast<float>(ImGui::GetTime() - pageShownAt_) / 0.22f, 0.0f, 1.0f);
    const float eased = 1.0f - (1.0f - enter) * (1.0f - enter) * (1.0f - enter);   // cubic out
    const float rise = std::round((1.0f - eased) * w::Px(8));
    const float mainW = pageB.x - pageA.x, mainH = std::max(1.0f, pageB.y - pageA.y - rise);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 0.15f + 0.85f * eased);
    ImGui::SetCursorScreenPos(ImVec2(pageA.x, pageA.y + rise));
    switch (page_) {
    case Page::Library: drawLibrary(mainW, mainH); break;
    case Page::Updates: drawUpdates(mainW, mainH); break;
    case Page::Help: drawHelp(mainW, mainH); break;
    case Page::Settings: drawSettings(mainW, mainH); break;
    case Page::Credits: drawCredits(mainW, mainH); break;
    case Page::Game: drawGamePage(mainW, mainH); break;
    }
    ImGui::PopStyleVar();
    if (headH > 0.0f) drawPageHead(sh, headH);
    // Pages are cut to a plain rectangle; this rounds them off to the panel.
    w::ShellCorners("##pagecorners", sh.mainA, sh.mainB);

    // Toast, in the page panel's bottom right corner.
    if (!toast_.empty() && ImGui::GetTime() < toastUntil_) {
        // It rises in and fades out (still in the render harness).
        const double now = ImGui::GetTime();
        if (toast_ != toastDrawn_ || toastUntil_ != toastDrawnUntil_) {
            toastDrawn_ = toast_;
            toastDrawnUntil_ = toastUntil_;
            toastShownAt_ = now;
        }
        float in = 1.0f, out = 1.0f;
        if (!opt_.harness) {
            in = std::clamp(static_cast<float>(now - toastShownAt_) / 0.20f, 0.0f, 1.0f);
            out = std::clamp(static_cast<float>(toastUntil_ - now) / 0.30f, 0.0f, 1.0f);
        }
        const float inE = 1.0f - (1.0f - in) * (1.0f - in) * (1.0f - in);
        ImFont* sf = th::F().smallText;
        const float tw = std::min(w::TextW(sf, toast_.c_str()), W * 0.6f);
        const float th2 = w::Px(40);
        const float toastRise = std::round((1.0f - inE) * w::Px(8));
        const ImVec2 b(sh.mainB.x - w::Px(20), sh.mainB.y - w::Px(20) + toastRise);
        const ImVec2 a(b.x - tw - w::Px(32), b.y - th2);
        ImDrawList* fg = ImGui::GetForegroundDrawList();
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, inE * out);
        w::RaisedPanel(fg, a, b, w::Radius(), th::Surface2(), 0.8f);
        w::DrawTextFit(fg, sf, ImVec2(a.x + w::Px(16), std::floor(a.y + (th2 - SmallPx()) * 0.5f)), th::Text(), toast_.c_str(), tw);
        ImGui::PopStyleVar();
    }
    ImGui::PopStyleVar();
    ImGui::End();
}

// Keys that work on every page: Ctrl+F finds a game, Esc and the mouse's back button go back.
void LibraryWindow::handleShortcuts()
{
    const ImGuiIO& io = ImGui::GetIO();
    if (trainer_.capturing() || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) return;
    if (io.KeyCtrl && !io.KeyShift && !io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_F, false)) {
        page_ = Page::Library;
        focusSearch_ = true;
        return;
    }
    // Esc first leaves a text field (ImGui does that itself); only then does it go back.
    const bool typing = io.WantTextInput || ImGui::IsAnyItemActive();
    const bool back = ImGui::IsMouseClicked(3) || (!typing && ImGui::IsKeyPressed(ImGuiKey_Escape, false));
    if (!back) return;
    if (page_ == Page::Game) page_ = Page::Library;
    else if (page_ == Page::Library && search_[0] != 0) search_[0] = 0;
}

// ---------------------------------------------------------------- page head
// The strip along the top of the game page: the way back to the library.
void LibraryWindow::drawPageHead(const w::Shell& sh, float h)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = sh.mainA;
    const float width = sh.mainB.x - sh.mainA.x;
    w::FadeLine(dl, a.x, a.x + width, a.y + h - 0.5f, w::Col(w::Alpha(kWhite, 0.07f)));
    const float pagePad = width >= w::Px(900) ? w::Px(32) : w::Px(24);
    const float bw = w::ButtonIconW("Back to library");
    // On the page content's right edge, which moves in when the page has a scrollbar.
    const float right = pageRight_ > a.x + bw ? std::min(pageRight_, a.x + width - pagePad) : a.x + width - pagePad;
    ImGui::SetCursorScreenPos(ImVec2(std::round(right - bw), a.y + std::round((h - w::ControlH()) * 0.5f)));
    if (w::ButtonIcon("##back", w::Icon::ChevronLeft, "Back to library", w::ButtonKind::Secondary, ImVec2(bw, 0))) page_ = Page::Library;
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal) && trainer_.hasFile())
        w::Tooltip("The trainer keeps running while you browse; the sidebar shows it and brings you back. Esc also goes back.");
    else if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        w::Tooltip("Back to your games. Esc does the same.");
}

// ---------------------------------------------------------------- sidebar
// A panel of its own: the brand, the pages, and at its foot what is running.
void LibraryWindow::drawSidebar(const w::Shell& sh)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = sh.sideA, b = sh.sideB;
    const float sw = b.x - a.x;
    const bool wide = sh.wide;
    const float pad = wide ? w::Px(12) : w::Px(8);

    // The brand. The startup animation lands its own exactly here and draws it until then.
    if (!hideBrand_) {
        w::BrandMarkAt(dl, sh.markPos, sh.markSize);
        if (wide) {
            ImFont* bf = th::F().brand;
            dl->AddText(bf, w::FontPx(bf), sh.namePos, w::Col(th::Text()), "Paradox");
        }
    }

    struct Item {
        const char* label;
        w::Icon icon;
        Page page;
        const char* tip;
    };
    const Item items[] = {
        {"Library", w::Icon::Grid, Page::Library, "Your games and their trainers"},
        {"Updates", w::Icon::Download, Page::Updates, "Trainer and app updates"},
        {"Help", w::Icon::Help, Page::Help, "Questions about using trainers, and a setup check"},
        {"Settings", w::Icon::Gear, Page::Settings, "Settings folder, developer mode, detection"},
        {"Credits", w::Icon::Info, Page::Credits, "Who made Paradox, trainer authors and licenses"},
    };
    float iy = a.y + sh.brandH + w::Px(4);
    const float itemH = w::Px(36);
    const float icon = w::Px(16);
    for (const Item& it : items) {
        const bool on = page_ == it.page || (it.page == Page::Library && page_ == Page::Game);
        const ImVec2 ia(a.x + pad, iy), ib(b.x - pad, iy + itemH);
        ImGui::SetCursorScreenPos(ia);
        ImGui::PushID(it.label);
        const bool clicked = ImGui::InvisibleButton("##nav", ImVec2(ib.x - ia.x, itemH));
        ImGui::PopID();
        const bool hov = ImGui::IsItemHovered();
        if (clicked) {
            if (it.page == Page::Help) openHelp(helpGameId_);
            else page_ = it.page;
        }
        if (on) {
            // The current page: a surface step and an accent bar on its left edge.
            dl->AddRectFilled(ia, ib, w::Col(w::Alpha(kWhite, hov ? 0.11f : 0.08f)), w::Radius());
            dl->AddRectFilled(ImVec2(ia.x, ia.y + w::Px(10)), ImVec2(ia.x + w::Px(3), ib.y - w::Px(10)), w::Col(th::Accent()), w::Px(1.5f));
        } else if (hov) {
            dl->AddRectFilled(ia, ib, w::Col(w::Alpha(kWhite, 0.08f)), w::Radius());
        }
        const ImVec4 ink = on || hov ? th::Text() : th::TextMuted();
        const float icx = wide ? ia.x + w::Px(12) + icon * 0.5f : (ia.x + ib.x) * 0.5f;
        w::DrawIcon(dl, it.icon, ImVec2(std::round(icx), std::round(iy + itemH * 0.5f)), w::Col(on ? th::Accent() : ink), icon);
        if (wide) {
            ImFont* f = on ? th::F().bodyBold : th::F().body;
            dl->AddText(f, w::FontPx(f), ImVec2(ia.x + w::Px(12) + icon + w::Px(12), std::floor(iy + (itemH - w::FontPx(f)) * 0.5f)), w::Col(ink), it.label);
        }
        if (it.page == Page::Updates) {
            // A newer version is out or ready to install.
            const UpdateStep us = updater_.status().step;
            if (us == UpdateStep::Available || us == UpdateStep::Ready)
                w::StatusDot(dl, wide ? ImVec2(ib.x - w::Px(14), std::round(iy + itemH * 0.5f)) : ImVec2(icx + icon * 0.5f + w::Px(2), iy + w::Px(10)), th::Accent(), w::Px(3));
        }
        if (hov) w::Tooltip(wide ? it.tip : it.label);
        if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        iy += itemH + w::Px(4);
    }

    // ---- the foot: one thing only, the trainer that is open, else a game that is running.
    // Click to go to it.
    const RunningGame* run = nullptr;
    for (const RunningGame& r : running_)
        if (!run || (r.hasTrainer && !run->hasTrainer)) run = &r;
    TrainerWindow::StatusLine st;
    st.dot = th::TextDim();
    enum class Go : uint8_t { Nowhere, TrainerGame, RunningGame } go = Go::Nowhere;
    if (page_ == Page::Game && trainer_.hasFile() && gameId_ == trainerGameId_) {
        st = trainer_.statusLine();
    } else if (!catalogError_.empty()) {
        st.dot = th::Bad();
        st.name = "Catalog not loaded";
        st.detail = catalogError_;
        st.tip = catalogError_;
    } else if (trainer_.hasFile()) {
        const EngineStatus& es = trainer_.engineStatus();
        st.name = trainer_.windowTitle().size() > 10 ? trainer_.windowTitle().substr(10) : std::string("Trainer");
        st.detail = es.state == EngineState::Attached ? "Trainer attached" : es.state == EngineState::Waiting ? "Waiting for the game" : "Trainer open";
        st.dot = es.state == EngineState::Attached ? th::Good() : es.state == EngineState::Waiting ? th::Warn() : th::TextDim();
        st.tip = "Back to the game whose trainer is open.";
        go = Go::TrainerGame;
    } else if (run) {
        st.dot = th::Good();
        st.name = run->name;
        st.detail = run->hasTrainer ? "Running, trainer ready" : "Running";
        st.tip = run->hasTrainer ? "This game is running. Click to open its trainer." : "This game is running. Click to open its page.";
        go = Go::RunningGame;
    } else if (!detected_.problems.empty()) {
        st.dot = th::Warn();
        st.detail = detected_.problems.front();
        st.tip = detected_.problems.front();
    } else {
        st.detail = "No game running";
    }
    const auto follow = [&] {
        if (go == Go::TrainerGame) {
            if (!trainerGameId_.empty()) openGame(trainerGameId_);
            else page_ = Page::Game;
        } else if (go == Go::RunningGame && run) {
            openGame(run->gameId);
        }
    };

    ImFont* sf = th::F().smallText;
    const float spx = SmallPx();
    if (!wide) {
        // Icons only: the dot, with the rest in its tooltip.
        const ImVec2 ia(a.x + pad, b.y - pad - itemH), ib(b.x - pad, b.y - pad);
        ImGui::SetCursorScreenPos(ia);
        const bool clicked = ImGui::InvisibleButton("##status", ImVec2(ib.x - ia.x, itemH));
        const bool hov = ImGui::IsItemHovered();
        if (hov && go != Go::Nowhere) {
            dl->AddRectFilled(ia, ib, w::Col(w::Alpha(kWhite, 0.08f)), w::Radius());
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
        w::StatusDot(dl, ImVec2(std::round((ia.x + ib.x) * 0.5f), std::round((ia.y + ib.y) * 0.5f)), st.dot);
        if (hov) {
            std::string tip = st.name;
            if (!st.detail.empty()) tip += (tip.empty() ? "" : "\n") + st.detail;
            if (go != Go::Nowhere && !st.tip.empty()) tip += "\n" + st.tip;
            w::Tooltip(tip.c_str());
        }
        if (clicked) follow();
        return;
    }

    const float lineH = w::Px(18);
    const float textX = a.x + pad + w::Px(12) + icon + w::Px(12);   // in line with the page names
    const float textW = b.x - pad - w::Px(8) - textX;
    float fy = b.y - pad - w::Px(4);
    // The credit, last.
    fy -= lineH;
    w::DrawCredit(dl, sf, spx, ImVec2(a.x + pad + w::Px(12) + w::CreditW(sf, spx), fy));
    fy -= w::Px(8);
    // The status, above it.
    const bool two = !st.name.empty() && !st.detail.empty();
    const float rowH = two ? w::Px(48) : itemH;
    fy -= rowH;
    {
        const ImVec2 ia(a.x + pad, fy), ib(b.x - pad, fy + rowH);
        ImGui::SetCursorScreenPos(ia);
        const bool clicked = ImGui::InvisibleButton("##status", ImVec2(ib.x - ia.x, rowH));
        const bool hov = ImGui::IsItemHovered();
        if (go != Go::Nowhere) {
            // Something to go to: a quiet row that lifts a step under the pointer.
            dl->AddRectFilled(ia, ib, w::Col(w::Alpha(kWhite, hov ? 0.10f : 0.05f)), w::Radius());
            if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
        const float first = two ? fy + w::Px(7) : std::floor(fy + (rowH - spx) * 0.5f);
        w::StatusDot(dl, ImVec2(std::round(a.x + pad + w::Px(12) + icon * 0.5f), std::round(first + spx * 0.5f + w::Px(1))), st.dot);
        bool cutName = false, cutDetail = false;
        if (two) {
            cutName = w::DrawTextFit(dl, th::F().smallText, ImVec2(textX, first), th::Text(), st.name.c_str(), textW);
            cutDetail = w::DrawTextFit(dl, sf, ImVec2(textX, first + lineH), th::TextMuted(), st.detail.c_str(), textW);
        } else {
            const std::string& only = st.name.empty() ? st.detail : st.name;
            cutDetail = w::DrawTextFit(dl, sf, ImVec2(textX, first), st.name.empty() ? th::TextMuted() : th::Text(), only.c_str(), textW);
        }
        if (hov) {
            std::string tip = st.tip;
            if (tip.empty() && (cutName || cutDetail)) tip = st.name + (two ? "\n" : "") + st.detail;
            if (!tip.empty()) w::Tooltip(tip.c_str());
        }
        if (clicked) follow();
    }
    // Developer mode: the catalog's date. A catalog that did not load is shown to everyone.
    const bool dev = opt_.devArg || settings_.dev;
    const std::string l1 = catalog_.updated.empty() ? std::string("No catalog loaded") : dev ? "Catalog of " + catalog_.updated : std::string();
    const std::string l2 = dev ? "Developer mode on" : "";
    if (!l1.empty()) {
        fy -= w::Px(8) + lineH * (dev ? 2.0f : 1.0f);
        w::DrawTextFit(dl, sf, ImVec2(a.x + pad + w::Px(12), fy), th::TextMuted(), l1.c_str(), sw - pad * 2 - w::Px(20));
        w::DrawTextFit(dl, sf, ImVec2(a.x + pad + w::Px(12), fy + lineH), th::TextDim(), l2.c_str(), sw - pad * 2 - w::Px(20));
    }
    fy -= w::Px(12);
    w::FadeLine(dl, a.x + pad, b.x - pad, fy + 0.5f, w::Col(th::Border()));
}

// ---------------------------------------------------------------- shared page parts
void LibraryWindow::drawPageTitle(const char* title, const std::string& sub)
{
    ImFont* tf = th::F().title;
    const ImVec2 o = ImGui::GetCursorScreenPos();
    const float iw = ImGui::GetContentRegionAvail().x;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddText(tf, w::FontPx(tf), ImVec2(o.x, o.y + std::floor((w::Px(32) - w::FontPx(tf)) * 0.5f)), w::Col(th::Text()), title);
    w::DrawTextFit(dl, th::F().body, ImVec2(o.x, o.y + w::Px(32)), th::TextMuted(), sub.c_str(), iw);
    ImGui::Dummy(ImVec2(iw, w::Px(32 + 20)));
}

// ---------------------------------------------------------------- library grid
void LibraryWindow::drawLibrary(float mw, float mh)
{
    const float padX = mw >= w::Px(900) ? w::Px(32) : w::Px(24);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padX, w::Px(24)));
    ImGui::BeginChild("##librarypage", ImVec2(mw, mh), ImGuiChildFlags_AlwaysUseWindowPadding, 0);
    ImGui::PopStyleVar();
    const float cw = ImGui::GetContentRegionAvail().x;
    // A running game with a trainer lends its art to the top of the library (fixed while it scrolls).
    for (const RunningGame& r : running_) {
        const LibraryGame* g = r.hasTrainer ? gameById(r.gameId) : nullptr;
        if (!g) continue;
        ImGuiWindow* win = ImGui::GetCurrentWindow();
        ImDrawList* bdl = win->DrawList;
        bdl->PushClipRect(win->Pos, ImVec2(win->Pos.x + win->Size.x, win->Pos.y + win->Size.y), false);
        drawBackdrop(bdl, *g, win->Pos, ImVec2(win->Pos.x + win->Size.x, win->Pos.y + std::min(win->Size.y, w::Px(400))));
        bdl->PopClipRect();
        break;
    }

    const bool dev = opt_.devArg || settings_.dev;
    size_t installed = 0, withTrainer = 0;
    for (const LibraryGame& g : games_) {
        if (!g.installed) continue;
        ++installed;
        if (g.usable() || (g.inCatalog && g.entry.status == TrainerStatus::Legacy)) ++withTrainer;
    }
    std::string sub;
    if (!catalogError_.empty()) sub = "The catalog could not be loaded: " + catalogError_;
    else if (installed == 0) sub = "Your games from Steam, Epic Games, GOG and your own list";
    else
        sub = std::to_string(installed) + (installed == 1 ? " game on this PC, " : " games on this PC, ") + std::to_string(withTrainer) +
              " with a trainer";
    drawPageTitle("Library", sub);
    ImGui::Dummy(ImVec2(0, w::Px(24)));
    if (search_[0] == 0)
        if (const LibraryGame* f = featuredGame(dev)) drawFeatured(*f, cw);
    drawRunningBand(cw);

    size_t ownedCount = 0;
    for (const LibraryGame& g : games_) ownedCount += ownedInLibrary(g, dev) ? 1 : 0;
    if (ownedCount == 0) {   // nothing to search: the empty state has its own Add game
        focusSearch_ = false;
        drawNoGames(cw);
        ImGui::EndChild();
        return;
    }
    // One row: the section label with its count on the left, search and Add game on the right.
    // Narrow windows put the label on its own row above.
    const float addW = w::ButtonIconW("Add game");
    const float labelW = w::TextW(th::F().heading, "Your games") + w::Px(8) + w::TextW(th::F().smallText, std::to_string(ownedCount).c_str());
    const bool oneRow = cw >= labelW + w::Px(32) + w::Px(200) + w::GapSm() + addW;
    {
        ImDrawList* ldl = ImGui::GetWindowDrawList();
        const ImVec2 lp = ImGui::GetCursorScreenPos();
        ImFont* hf = th::F().heading;
        ImFont* sf = th::F().smallText;
        const float lh = oneRow ? w::ControlH() : w::Px(24);
        ldl->AddText(hf, w::FontPx(hf), ImVec2(lp.x, std::floor(lp.y + (lh - w::FontPx(hf)) * 0.5f)), w::Col(th::Text()), "Your games");
        const std::string n = std::to_string(ownedCount);
        ldl->AddText(sf, SmallPx(), ImVec2(lp.x + w::TextW(hf, "Your games") + w::Px(8), std::floor(lp.y + (lh - SmallPx()) * 0.5f + w::Px(1))),
                     w::Col(th::TextMuted()), n.c_str());
        if (!oneRow) ImGui::Dummy(ImVec2(cw, lh + w::Px(12)));
    }
    const ImVec2 bar = ImGui::GetCursorScreenPos();
    const float searchW = oneRow ? std::min(w::Px(320), cw - labelW - w::Px(32) - w::GapSm() - addW)
                                 : std::max(w::Px(160), std::min(w::Px(360), cw - addW - w::Px(16)));
    const ImVec2 tb(oneRow ? bar.x + cw - addW - w::GapSm() - searchW : bar.x, bar.y);
    ImGui::SetCursorScreenPos(tb);
    ImGui::SetNextItemWidth(searchW);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(w::Px(12 + 16 + 8), ImGui::GetStyle().FramePadding.y));
    if (focusSearch_) {
        ImGui::SetKeyboardFocusHere();
        focusSearch_ = false;
    }
    ImGui::InputTextWithHint("##search", "Search games", search_, sizeof(search_));
    const bool searching = ImGui::IsItemActive();
    ImGui::PopStyleVar();
    w::InsetItem();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    // The shortcut, as keys at the end of the empty field.
    if (search_[0] == 0 && !searching && searchW >= w::Px(260)) {
        const float kw = w::KeycapW("Ctrl") + w::Px(4) + w::KeycapW("F");
        const ImVec2 kp(tb.x + searchW - w::Px(8) - kw, tb.y + std::round((w::ControlH() - w::Px(24)) * 0.5f) + w::Px(1));
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.7f);
        const float k1 = w::KeycapAt(dl, kp, "Ctrl");
        w::KeycapAt(dl, ImVec2(kp.x + k1 + w::Px(4), kp.y), "F");
        ImGui::PopStyleVar();
    }
    w::DrawIcon(dl, w::Icon::Search, ImVec2(tb.x + w::Px(12 + 8), std::round(tb.y + w::ControlH() * 0.5f)), w::Col(th::TextMuted()), w::Px(16));
    ImGui::SetCursorScreenPos(ImVec2(bar.x + cw - addW, bar.y));
    if (w::ButtonIcon("##addgame", w::Icon::Plus, "Add game")) addGameRequested_ = true;
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        w::Tooltip("Pick a game's exe to add it to your library, for games Paradox did not find in a store.");
    ImGui::SetCursorScreenPos(ImVec2(bar.x, bar.y + w::ControlH() + w::Px(20)));

    // Grid.
    std::vector<size_t> shown;
    size_t owned = 0;
    for (size_t i = 0; i < games_.size(); ++i) {
        if (!ownedInLibrary(games_[i], dev)) continue;
        ++owned;
        if (matchesSearch(games_[i], search_)) shown.push_back(i);
    }
    if (owned == 0) {
        drawNoGames(cw);
    } else if (shown.empty()) {
        Paragraph("None of your games match \"" + std::string(search_) + "\".", th::TextMuted());
    } else {
        const float gap = w::Px(16);
        const float minW = w::Px(168), maxW = w::Px(200);
        const int cols = std::max(1, static_cast<int>((cw + gap) / (minW + gap)));
        const float cardW = std::min(maxW, std::floor((cw - gap * static_cast<float>(cols - 1)) / static_cast<float>(cols)));
        const float coverH = std::round(cardW * 4.0f / 3.0f);
        const float metaH = w::Px(12 + 20 + 6 + 20 + 12);
        const ImVec2 g0 = ImGui::GetCursorScreenPos();
        // After the last game (when not searching): a tile that adds one.
        const bool addTile = search_[0] == 0;
        const size_t cells = shown.size() + (addTile ? 1 : 0);
        if (cardHover_.size() != games_.size() + 1) cardHover_.assign(games_.size() + 1, 0.0f);
        for (size_t k = 0; k < cells; ++k) {
            const int col = static_cast<int>(k % static_cast<size_t>(cols)), row = static_cast<int>(k / static_cast<size_t>(cols));
            const ImVec2 p(g0.x + static_cast<float>(col) * (cardW + gap), g0.y + static_cast<float>(row) * (coverH + metaH + gap));
            if (k < shown.size()) drawCard(games_[shown[k]], shown[k], p, cardW, coverH, metaH);
            else drawAddTile(p, cardW, coverH + metaH, games_.size());
        }
        const int rows = static_cast<int>((cells + static_cast<size_t>(cols) - 1) / static_cast<size_t>(cols));
        ImGui::SetCursorScreenPos(g0);
        ImGui::Dummy(ImVec2(cw, static_cast<float>(rows) * (coverH + metaH + gap) - gap + w::Px(8)));
    }
    w::EndScrollChild();
}

const LibraryGame* LibraryWindow::featuredGame(bool dev) const
{
    auto usable = [&](const LibraryGame& g) {
        return ownedInLibrary(g, dev) && g.inCatalog && (g.usable() || g.entry.status == TrainerStatus::Legacy);
    };
    for (const RunningGame& r : running_)
        if (const LibraryGame* g = gameById(r.gameId); g && usable(*g)) return g;
    for (const LibraryGame& g : games_)
        if (usable(g) && !g.entry.hidden) return &g;
    for (const LibraryGame& g : games_)
        if (usable(g)) return &g;
    return nullptr;
}

// The featured game: its art behind glass, the cover, what the trainer does, and the next step.
void LibraryWindow::drawFeatured(const LibraryGame& g, float cw)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool wide = cw >= w::Px(760);
    const float H = wide ? w::Px(216) : w::Px(184);
    const ImVec2 a = ImGui::GetCursorScreenPos(), b(a.x + cw, a.y + H);
    const float r = w::RadiusCard();

    // Art: the blurred cover across the banner, cropped to its shape; the game's hue without one.
    w::RaisedShadow(dl, a, b, r, 1.2f);
    if (const Texture* t = texture(g.cover, true); t && t->width > 0) {
        const float bandAspect = cw / H, imgAspect = static_cast<float>(t->width) / static_cast<float>(t->height);
        const float f = std::min(1.0f, imgAspect / bandAspect);
        const float v0 = 0.18f, v1 = std::min(1.0f, v0 + f);
        dl->AddImageRounded(t->id, a, b, ImVec2(0, v0), ImVec2(1, v1), w::Col(kWhite), r);
    } else {
        const float hue = HueOf(g.entry.id);
        w::GradientRect(dl, a, b, r, w::Col(Hsl(hue, 0.42f, 0.30f)), w::Col(Hsl(hue, 0.40f, 0.14f)));
    }
    // Veil: the card colour, heavy behind the text on the left, lighter to the right; then the grid and edge.
    w::GradientRect(dl, a, b, r, w::Col(w::Alpha(th::Surface(), 0.90f)), w::Col(w::Alpha(th::Surface(), 0.42f)));
    w::GradientRect(dl, a, b, r, w::Col(w::Alpha(th::Surface(), 0.0f)), w::Col(w::Alpha(th::Surface(), 0.20f)), true);
    dl->PushClipRect(ImVec2(a.x + r, a.y + 1), ImVec2(b.x - r, b.y - 1), true);
    w::PageGrid(dl, a, b, w::Px(24), ImVec2(b.x - w::Px(80), a.y));
    dl->PopClipRect();
    dl->AddRect(a, b, w::Col(w::Alpha(kWhite, 0.08f)), r);

    // Cover.
    const float pad = w::Px(24);
    const float coverH = H - pad * 2, coverW = std::round(coverH * 0.75f);
    const ImVec2 ca(a.x + pad, a.y + pad), cb(ca.x + coverW, ca.y + coverH);
    w::RaisedShadow(dl, ca, cb, w::Radius(), 1.0f);
    drawCover(dl, g, ca, cb, w::Radius(), 0, pad - w::Px(6));
    dl->AddRect(ca, cb, w::Col(w::Alpha(kWhite, 0.10f)), w::Radius());

    // Right column (wide only): a few of the trainer's cheats, by name.
    float rightW = 0;
    const size_t names = std::min<size_t>(g.entry.cheatNames.size(), 4);
    if (wide && names > 0) rightW = std::min(w::Px(260), std::round(cw * 0.30f));

    // Text.
    const float tx = cb.x + w::Px(24);
    const float textW = b.x - pad - (rightW > 0 ? rightW + w::Px(24) : 0) - tx;
    ImFont* sf = th::F().smallText;
    const float spx = SmallPx();
    const RunningGame* run = findRunning(running_, g.entry.id);
    const bool mine = trainer_.hasFile() && trainerGameId_ == g.entry.id;
    const bool attached = mine && trainer_.engineStatus().state == EngineState::Attached;
    const bool plug = g.isPlugin();
    const PluginView pv = plug ? pluginView(g) : PluginView{};
    std::string eyebrow;
    ImVec4 eyeCol = th::TextMuted();
    if (attached) eyebrow = "Running, trainer attached", eyeCol = th::Good();
    else if (plug && pv.state == PluginView::State::Loaded) eyebrow = "Running, trainer loaded", eyeCol = th::Good();
    else if (plug && pv.state == PluginView::State::Busy) eyebrow = pv.line, eyeCol = th::Accent();
    else if (run) eyebrow = plug ? "Running without its trainer" : "Running now", eyeCol = th::Good();
    else if (g.entry.status == TrainerStatus::Legacy) eyebrow = "Trainer with its own launcher";
    else if (g.entry.status == TrainerStatus::Beta) eyebrow = "Beta trainer";
    else eyebrow = "Trainer ready";
    float y = ca.y + w::Px(2);
    if (run) {
        w::DrawIcon(dl, w::Icon::Pulse, ImVec2(std::round(tx + w::Px(7)), std::round(y + w::Px(10))), w::Col(eyeCol), w::Px(14));
        w::DrawTextFit(dl, sf, ImVec2(tx + w::Px(20), std::floor(y + (w::Px(20) - spx) * 0.5f)), eyeCol, eyebrow.c_str(), textW - w::Px(20));
    } else {
        dl->AddCircleFilled(ImVec2(tx + w::Px(3), std::round(y + w::Px(10))), w::Px(3), w::Col(th::Accent()));
        w::DrawTextFit(dl, sf, ImVec2(tx + w::Px(14), std::floor(y + (w::Px(20) - spx) * 0.5f)), eyeCol, eyebrow.c_str(), textW - w::Px(14));
    }
    y += w::Px(24);
    ImFont* hf = th::F().hero;
    const bool clipped = w::DrawTextFit(dl, hf, ImVec2(tx, y), th::Text(), g.entry.name.c_str(), textW);
    if (clipped && ImGui::IsMouseHoveringRect(ImVec2(tx, y), ImVec2(tx + textW, y + w::FontPx(hf)))) w::Tooltip(g.entry.name.c_str());
    y += w::FontPx(hf) + w::Px(6);
    {
        // Short facts with a small dot between them.
        std::vector<std::string> facts;
        if (g.installed) facts.push_back(installSourceName(g.source));
        facts.push_back(std::to_string(g.entry.cheats) + (g.entry.cheats == 1 ? " cheat" : " cheats"));
        float fx = tx;
        dl->PushClipRect(ImVec2(tx, y), ImVec2(tx + textW, y + w::Px(20)), true);
        for (size_t i = 0; i < facts.size(); ++i) {
            if (i) {
                dl->AddCircleFilled(ImVec2(std::round(fx + w::Px(10)), std::round(y + spx * 0.5f) + w::Px(1) + 0.5f), w::Px(1.5f), w::Col(th::TextDim()), 8);
                fx += w::Px(20);
            }
            dl->AddText(sf, spx, ImVec2(std::round(fx), y), w::Col(th::TextMuted()), facts[i].c_str());
            fx += w::TextW(sf, facts[i].c_str());
        }
        dl->PopClipRect();
    }
    y += w::Px(20);
    // Summary, if two lines of it fit above the buttons.
    const float btnY = cb.y - w::ControlH();
    if (!g.entry.summary.empty()) {
        ImFont* bf = th::F().body;
        const float sw = std::min(textW, w::Px(520));
        const float sh = WrappedH(bf, g.entry.summary, sw);
        if (y + w::Px(8) + sh <= btnY - w::Px(12)) DrawWrapped(dl, bf, ImVec2(tx, y + w::Px(8)), th::TextMuted(), g.entry.summary, sw);
    }

    // Buttons: open the trainer (or its page), and Play.
    ImGui::SetCursorScreenPos(ImVec2(tx, btnY));
    ImGui::PushID("##featured");
    const char* label = attached || mine ? "Show trainer" : (g.entry.status == TrainerStatus::Legacy ? "How to use it" : "Open trainer");
    bool loadNow = false;   // an in-game trainer: the button starts the load, then shows its page
    if (plug) {
        loadNow = pv.state == PluginView::State::Idle || pv.state == PluginView::State::Failed;
        label = pv.state == PluginView::State::Busy ? "Show progress" : (pv.state == PluginView::State::Loaded || !loadNow ? "Trainer page" : (run ? "Load trainer" : "Play with trainer"));
    }
    if (w::Button(label, w::ButtonKind::Primary)) {
        if (loadNow) startPlugin(g);
        openGame(g.entry.id);
    }
    // Play only where the trainer runs in Paradox: a legacy trainer's own launcher starts the game.
    if (!run && !plug && g.entry.status != TrainerStatus::Legacy && launchTarget(g).kind != LaunchTarget::Kind::None) {
        ImGui::SameLine(0.0f, w::GapSm());
        if (w::ButtonIcon("##featured_play", w::Icon::Play, "Play", w::ButtonKind::Secondary)) play(g);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) w::Tooltip(("Start " + g.entry.name + " through " + launchTarget(g).description + ".").c_str());
    }
    ImGui::PopID();

    if (rightW > 0) {
        const float rx = b.x - pad - rightW;
        float ry = ca.y;
        w::FadeLineV(dl, rx - w::Px(24), ca.y, cb.y, w::Col(w::Alpha(th::Sky(), 0.10f)));
        dl->AddText(sf, spx, ImVec2(rx, std::floor(ry + (w::Px(20) - spx) * 0.5f)), w::Col(th::TextMuted()), "Includes");
        if (g.entry.cheats > static_cast<int>(names)) {
            const std::string more = "+" + std::to_string(g.entry.cheats - static_cast<int>(names)) + " more";
            dl->AddText(sf, spx, ImVec2(std::round(rx + rightW - w::TextW(sf, more.c_str())), std::floor(ry + (w::Px(20) - spx) * 0.5f)), w::Col(th::TextDim()), more.c_str());
        }
        // Four rows share what is left of the cover's height, so the last one ends on its bottom edge.
        const float listTop = ca.y + w::Px(28), gapY = w::Px(6);
        const float rowH = std::floor((cb.y - listTop - gapY * 3.0f) / 4.0f);
        ry = names == 4 ? cb.y - (rowH * 4.0f + gapY * 3.0f) : listTop;
        for (size_t i = 0; i < names; ++i) {
            const std::string& n = g.entry.cheatNames[i];
            dl->AddRectFilled(ImVec2(rx, ry), ImVec2(rx + rightW, ry + rowH), w::Col(w::Alpha(th::Inset(), 0.55f)), w::RadiusSm());
            dl->AddRect(ImVec2(rx, ry), ImVec2(rx + rightW, ry + rowH), w::Col(w::Alpha(kWhite, 0.08f)), w::RadiusSm());
            dl->AddCircleFilled(ImVec2(rx + w::Px(12), ry + rowH * 0.5f), w::Px(2.5f), w::Col(th::Accent()));
            w::DrawTextFit(dl, sf, ImVec2(rx + w::Px(22), std::floor(ry + (rowH - spx) * 0.5f)), th::Text(), n.c_str(), rightW - w::Px(32));
            ry += rowH + gapY;
        }
    }

    ImGui::SetCursorScreenPos(a);
    ImGui::Dummy(ImVec2(cw, H + w::Px(24)));
}

// No game of the user's was found: say so plainly, with what to do. No example games.
void LibraryWindow::drawNoGames(float cw)
{
    const size_t n = trainerCount(catalog_);
    const float cardW = std::min(cw, w::Px(560));
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::round((cw - cardW) * 0.5f));
    ImGui::Dummy(ImVec2(0, w::Px(24)));
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::round((cw - cardW) * 0.5f));
    if (w::BeginCard("##nogames", ImVec2(cardW, 0))) {
        const float iw = ImGui::GetContentRegionAvail().x;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 o = ImGui::GetCursorScreenPos();
        // A small grid tile with the search mark: "looked, found nothing".
        const float tile = w::Px(48);
        w::GridField(dl, o, ImVec2(o.x + tile, o.y + tile), w::Radius(), w::Px(8));
        w::DrawIcon(dl, w::Icon::Search, ImVec2(o.x + tile * 0.5f, o.y + tile * 0.5f), w::Col(th::Accent()), w::Px(20));
        ImGui::Dummy(ImVec2(iw, tile + w::Px(16)));
        ImGui::PushFont(th::F().heading);
        ImGui::TextUnformatted("No games of yours with a trainer yet");
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, w::Px(8)));
        const std::string body = (n == 1 ? std::string("Paradox has a trainer for 1 game so far, and it was not found")
                                          : "Paradox has trainers for " + std::to_string(n) + " games so far, and none of them was found") +
                                 " in Steam, Epic Games or GOG. If one is installed somewhere else, add its exe with Add game. New trainers "
                                 "arrive with catalog updates.";
        Paragraph(body, th::TextMuted());
        ImGui::Dummy(ImVec2(0, w::Px(16)));
        if (w::ButtonIcon("##nogames_add", w::Icon::Plus, "Add game", w::ButtonKind::Primary)) addGameRequested_ = true;
        ImGui::SameLine(0.0f, w::GapSm());
        if (w::Button("Supported games##nogames_site", w::ButtonKind::Secondary)) {
            std::string err = "the render harness does not open the browser";
            if (!opt_.harness && platform_.openUrl) err = platform_.openUrl(kSupportedGamesUrl);
            if (!err.empty()) toast("Could not open the website: " + err);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) w::Tooltip("Open the list of games Paradox has trainers for, on the Paradox website.");
        ImGui::SameLine(0.0f, w::GapSm());
        if (w::Button("Scan again##nogames_scan", w::ButtonKind::Ghost)) {
            detected_ = detectInstalled(opt_.sources, manualGamesPath(opt_.settingsRoot));
            rebuild();
            updateRunning();
        }
    }
    w::EndCard();
}

void LibraryWindow::drawCard(const LibraryGame& g, size_t index, ImVec2 p, float cw, float coverH, float metaH)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 b(p.x + cw, p.y + coverH + metaH);
    ImGui::SetCursorScreenPos(p);
    ImGui::PushID(static_cast<int>(index));
    ImGui::SetNextItemAllowOverlap();   // the favourite star sits on the card and takes its own clicks
    const bool clicked = ImGui::InvisibleButton("##card", ImVec2(cw, coverH + metaH));
    ImGui::PopID();
    // Also under the pointer while it is on the star, which is an item of its own.
    const bool hov = ImGui::IsItemHovered() || (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(p, b));
    const float r = w::RadiusCard();
    // Hover: the card lifts a few pixels and its edge lights up, eased both ways.
    float ht = hov ? 1.0f : 0.0f;
    if (index < cardHover_.size()) {
        float& t = cardHover_[index];
        t = opt_.harness ? ht : std::clamp(t + (hov ? 1.0f : -1.0f) * ImGui::GetIO().DeltaTime / 0.14f, 0.0f, 1.0f);
        ht = 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
    }
    p.y -= std::round(ht * w::Px(3));
    b.y = p.y + coverH + metaH;
    w::RaisedShadow(dl, p, b, r, 1.0f + 0.6f * ht);
    dl->AddRectFilled(p, b, w::Col(ImLerp(th::Surface(), th::Surface2(), ht)), r);
    drawCover(dl, g, p, ImVec2(b.x, p.y + coverH), r, ImDrawFlags_RoundCornersTop);
    dl->AddRect(p, b, w::Col(w::Alpha(kWhite, 0.05f)), r);
    if (ht > 0.0f) dl->AddRect(p, b, w::Col(w::Alpha(th::Accent(), 0.45f * ht)), r);

    // The favourite star, in the cover's top right corner: there for a favourite, and for any
    // game while the pointer (or the keyboard focus) is on its card.
    {
        const bool fav = settings_.favourite(g.entry.id);
        const float box = w::Px(28);
        ImGui::SetCursorScreenPos(ImVec2(b.x - w::Px(8) - box, p.y + w::Px(8)));
        ImGui::PushID(static_cast<int>(index));
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * (fav ? 1.0f : std::max(ht, 0.01f)));
        if (w::IconToggle("##favourite", w::Icon::Star, w::Icon::StarFilled, fav,
                          fav ? "Remove from favorites" : "Add to favorites. Favorites come first in your library.", box, fav || ht > 0.0f, true))
            favouriteFlip_ = g.entry.id;
        ImGui::PopStyleVar();
        ImGui::PopID();
    }

    // Name, then the trainer's status on the left (a dot and a few words) and the cheat count on
    // the right. Only the favourite star sits on the art.
    const std::vector<Badge> badges = libraryBadges(g);
    const float mx = p.x + w::Px(12), my = p.y + coverH + w::Px(12), mw = cw - w::Px(24);
    ImFont* nf = th::F().bodyBold;
    const bool nameClipped = w::DrawTextFit(dl, nf, ImVec2(mx, my + std::floor((w::Px(20) - w::FontPx(nf)) * 0.5f)), th::Text(), g.entry.name.c_str(), mw);
    ImFont* sf = th::F().smallText;
    const float spx = SmallPx();
    const float ly = my + w::Px(20 + 6);
    const float sty = std::floor(ly + (w::Px(20) - spx) * 0.5f);
    std::string right;
    if (g.inCatalog && g.entry.status != TrainerStatus::Planned) right = std::to_string(g.entry.cheats) + (g.entry.cheats == 1 ? " cheat" : " cheats");
    const float rw = right.empty() ? 0.0f : w::TextW(sf, right.c_str());
    if (!right.empty()) dl->AddText(sf, spx, ImVec2(std::round(mx + mw - rw), sty), w::Col(th::TextMuted()), right.c_str());
    const float leftW = mw - (rw > 0.0f ? rw + w::Px(8) : 0.0f);
    std::string statusTip;
    if (findRunning(running_, g.entry.id)) {
        w::DrawIcon(dl, w::Icon::Pulse, ImVec2(std::round(mx + w::Px(7)), std::round(ly + w::Px(10))), w::Col(th::Good()), w::Px(14));
        w::DrawTextFit(dl, sf, ImVec2(mx + w::Px(20), sty), th::Good(), "Running", leftW - w::Px(20));
    } else if (!g.installed) {
        w::StatusDot(dl, ImVec2(mx + w::Px(4), ly + w::Px(10)), th::TextDim());
        w::DrawTextFit(dl, sf, ImVec2(mx + w::Px(16), sty), th::TextMuted(), "Not installed", leftW - w::Px(16));
    } else if (!badges.empty()) {
        const Badge& bd = badges.front();
        w::StatusDot(dl, ImVec2(mx + w::Px(4), ly + w::Px(10)), ToneColor(bd.tone));
        const bool cut = w::DrawTextFit(dl, sf, ImVec2(mx + w::Px(16), sty), th::TextMuted(), bd.text.c_str(), leftW - w::Px(16));
        statusTip = cut ? bd.text + ". " + bd.tip : bd.tip;
    }
    if (hov) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (nameClipped && ImGui::IsMouseHoveringRect(ImVec2(mx, my), ImVec2(mx + mw, my + w::Px(20)))) w::Tooltip(g.entry.name.c_str());
        else if (!statusTip.empty() && ImGui::IsMouseHoveringRect(ImVec2(mx, ly), ImVec2(mx + leftW, ly + w::Px(20)))) w::Tooltip(statusTip.c_str());
    }
    if (clicked) openGame(g.entry.id);
}

// The last cell of the grid: add a game Paradox did not find in a store.
void LibraryWindow::drawAddTile(ImVec2 p, float cw, float h, size_t slot)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 b(p.x + cw, p.y + h);
    ImGui::SetCursorScreenPos(p);
    const bool clicked = ImGui::InvisibleButton("##addtile", ImVec2(cw, h));
    const bool hov = ImGui::IsItemHovered();
    float ht = hov ? 1.0f : 0.0f;
    if (slot < cardHover_.size()) {
        float& t = cardHover_[slot];
        t = opt_.harness ? ht : std::clamp(t + (hov ? 1.0f : -1.0f) * ImGui::GetIO().DeltaTime / 0.14f, 0.0f, 1.0f);
        ht = 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
    }
    const float r = w::RadiusCard();
    dl->AddRectFilled(p, b, w::Col(w::Alpha(th::Surface(), 0.25f + 0.30f * ht)), r);
    w::DashedRect(dl, p, b, r, w::Col(ImLerp(w::Alpha(th::Sky(), 0.22f), w::Alpha(th::Accent(), 0.70f), ht)), w::Px(6), w::Px(5));
    // Plus in a ring, then two lines of text, centred as a block.
    const float ring = w::Px(44);
    ImFont* nf = th::F().bodyBold;
    ImFont* sf = th::F().smallText;
    const float blockH = ring + w::Px(16) + w::Px(20) + w::Px(4) + w::Px(18);
    const float cx = std::round((p.x + b.x) * 0.5f);
    float y = std::round(p.y + (h - blockH) * 0.5f);
    {
        const ImVec2 ra(cx - ring * 0.5f, y), rb(cx + ring * 0.5f, y + ring);
        dl->AddRectFilled(ra, rb, w::Col(w::Alpha(th::Surface2(), 0.55f + 0.45f * ht)), w::Radius());
        dl->AddRect(ra, rb, w::Col(w::Alpha(th::Sky(), 0.14f + 0.20f * ht)), w::Radius());
    }
    w::DrawIcon(dl, w::Icon::Plus, ImVec2(cx, std::round(y + ring * 0.5f)), w::Col(ImLerp(th::TextMuted(), th::Accent(), ht)), w::Px(18));
    y += ring + w::Px(16);
    const char* title = "Add a game";
    dl->AddText(nf, w::FontPx(nf), ImVec2(std::round(cx - w::TextW(nf, title) * 0.5f), std::floor(y + (w::Px(20) - w::FontPx(nf)) * 0.5f)),
                w::Col(ImLerp(th::TextMuted(), th::Text(), ht)), title);
    y += w::Px(24);
    const char* line = cw >= w::Px(150) ? "Pick its exe file" : "Pick its exe";
    dl->AddText(sf, SmallPx(), ImVec2(std::round(cx - w::TextW(sf, line) * 0.5f), std::floor(y + (w::Px(18) - SmallPx()) * 0.5f)),
                w::Col(th::TextDim()), line);
    if (hov) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
            w::Tooltip("For a game Paradox did not find in Steam, Epic Games or GOG. Nothing is copied or changed.");
    }
    if (clicked) addGameRequested_ = true;
}

// ============================================================================ in-game trainers
namespace {

std::string MenuKey(const LibraryGame& g) { return g.entry.pluginKey.empty() ? std::string("Insert") : g.entry.pluginKey; }

}  // namespace

LibraryWindow::PluginView LibraryWindow::pluginView(const LibraryGame& g)
{
    PluginView v;
    const RunningGame* run = findRunning(running_, g.entry.id);
    v.running = run != nullptr;
    const std::string loadedLine = "The trainer is loaded. Press " + MenuKey(g) + " in the game to open its menu.";
    if (!g.hasPlugin()) {
        v.state = PluginView::State::Missing;
        v.line = "The trainer's file is not in this copy of Paradox.";
        v.hint = "Get a fresh copy of Paradox to use this trainer.";
        return v;
    }
    if (opt_.harness) {
        // Fixed states for screenshots; the harness never opens a process.
        if (opt_.pluginState == "waiting") {
            v.state = PluginView::State::Busy;
            v.step = PluginStep::WaitingForGame;
            v.line = "Waiting for the game window... 12 s";
        } else if (opt_.pluginState == "loaded") {
            v.state = PluginView::State::Loaded;
            v.step = PluginStep::Loaded;
            v.line = loadedLine;
        } else if (opt_.pluginState == "failed") {
            v.state = PluginView::State::Failed;
            v.step = PluginStep::Failed;
            v.line = "Could not load the trainer into the game: cannot open the game process: Access is denied (5)";
            v.hint = "The game runs with more rights than Paradox. Start the game normally (not as administrator), or run Paradox as administrator.";
        }
    } else {
        if (plugin_.gameId() == g.entry.id) {
            const PluginStatus st = plugin_.status();
            switch (st.step) {
            case PluginStep::StartingGame:
            case PluginStep::WaitingForGame:
            case PluginStep::Settling:
            case PluginStep::Loading:
                v.state = PluginView::State::Busy;
                v.step = st.step;
                v.line = st.message;
                break;
            case PluginStep::Loaded:
                if (run && run->pid == st.pid) {
                    v.state = PluginView::State::Loaded;
                    v.step = st.step;
                    v.line = loadedLine;
                }
                break;
            case PluginStep::Failed:
                v.state = PluginView::State::Failed;
                v.step = st.step;
                v.line = st.message;
                v.hint = st.hint;
                break;
            case PluginStep::Cancelled:
                v.line = st.message;
                break;
            case PluginStep::Idle: break;
            }
        }
        if (v.state == PluginView::State::Idle && run && platform_.pluginLoaded) {
            // Loaded earlier (before Paradox started, or by an older launcher)? Ask now and then.
            const double now = ImGui::GetTime();
            if (pluginSeenGame_ != g.entry.id || pluginSeenPid_ != run->pid || now - pluginSeenAt_ > 5.0) {
                pluginSeenGame_ = g.entry.id;
                pluginSeenPid_ = run->pid;
                pluginSeenAt_ = now;
                pluginSeenLoaded_ = platform_.pluginLoaded(run->pid, g.pluginDll);
            }
            if (pluginSeenLoaded_) {
                v.state = PluginView::State::Loaded;
                v.step = PluginStep::Loaded;
                v.line = loadedLine;
            }
        }
    }
    if (v.line.empty())
        v.line = run ? g.entry.name + " is running without the trainer." : (g.installed ? "Ready. The game is not running." : "The game is not installed on this PC.");
    return v;
}

void LibraryWindow::startPlugin(const LibraryGame& g)
{
    if (!g.hasPlugin() || plugin_.busy()) return;
    if (opt_.harness || !platform_.pluginOps) {
        toast("The render harness does not start games.");
        return;
    }
    const LaunchTarget t = launchTarget(g);
    PluginRequest req;
    req.exeName = g.entry.process;
    req.dll = g.pluginDll;
    req.gameName = g.entry.name;
    req.mayStartGame = t.kind != LaunchTarget::Kind::None;
    auto launch = platform_.launch;
    plugin_.reset();
    pluginStepSeen_ = PluginStep::StartingGame;
    pluginSeenAt_ = -1e9;
    plugin_.start(g.entry.id, std::move(req), platform_.pluginOps([launch, t]() -> std::string {
        return launch ? launch(t) : std::string("this copy of Paradox cannot start games");
    }));
}

// Says so once when a load ends.
void LibraryWindow::pollPlugin()
{
    if (plugin_.gameId().empty()) return;
    const PluginStatus st = plugin_.status();
    if (st.step == pluginStepSeen_) return;
    pluginStepSeen_ = st.step;
    const LibraryGame* g = gameById(plugin_.gameId());
    if (st.step == PluginStep::Loaded && g) {
        toast((st.alreadyLoaded ? "The trainer was already loaded. Press " : "Trainer loaded. Press ") + MenuKey(*g) + " in " + g->entry.name + " to open its menu.", 8.0);
        pluginSeenAt_ = -1e9;
    } else if (st.step == PluginStep::Failed) {
        toast(st.message, 8.0);
    }
}

void LibraryWindow::drawPluginCard(const LibraryGame& g, const PluginView& v)
{
    using State = PluginView::State;
    w::CardHeader("In-game trainer", v.state == State::Loaded ? "Loaded" : (v.state == State::Busy ? "Working" : nullptr));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float iw = ImGui::GetContentRegionAvail().x;

    // Status: a dot, one line, and advice when something went wrong.
    {
        const ImVec4 tone = v.state == State::Loaded ? th::Good()
                            : (v.state == State::Failed || v.state == State::Missing ? th::Warn() : (v.state == State::Busy ? th::Accent() : th::TextDim()));
        const ImVec2 sp = ImGui::GetCursorScreenPos();
        ImFont* bf = th::F().body;
        const float textX = w::Px(20);
        const float h = std::max(w::Px(22), WrappedH(bf, v.line, iw - textX));
        dl->AddRectFilled(sp, ImVec2(sp.x + iw, sp.y + h + w::Px(20)), w::Col(w::Alpha(th::Inset(), 0.50f)), w::Radius());
        dl->AddRect(sp, ImVec2(sp.x + iw, sp.y + h + w::Px(20)), w::Col(w::Alpha(tone, 0.30f)), w::Radius());
        w::StatusDot(dl, ImVec2(sp.x + w::Px(16), sp.y + w::Px(10) + w::Px(11)), tone, 4.0f);
        DrawWrapped(dl, bf, ImVec2(sp.x + w::Px(12) + textX, sp.y + w::Px(10) + w::Px(1)), th::Text(), v.line, iw - textX - w::Px(24));
        if (v.state == State::Busy) {
            // A light running along the bottom edge while it works (still in the harness).
            const float t = opt_.harness ? 0.35f : static_cast<float>(std::fmod(ImGui::GetTime() * 0.6, 1.0));
            const float bw = iw * 0.28f, bx = sp.x + (iw + bw) * t - bw;
            const float y = sp.y + h + w::Px(20) - w::Px(2);
            dl->PushClipRect(ImVec2(sp.x + w::Radius(), y), ImVec2(sp.x + iw - w::Radius(), y + w::Px(2)), true);
            w::GradientRect(dl, ImVec2(bx, y), ImVec2(bx + bw * 0.5f, y + w::Px(2)), 0.0f, w::Col(w::Alpha(th::Accent(), 0.0f)), w::Col(th::Accent()), true);
            w::GradientRect(dl, ImVec2(bx + bw * 0.5f, y), ImVec2(bx + bw, y + w::Px(2)), 0.0f, w::Col(th::Accent()), w::Col(w::Alpha(th::Accent(), 0.0f)), true);
            dl->PopClipRect();
        }
        ImGui::Dummy(ImVec2(iw, h + w::Px(20)));
        if (!v.hint.empty()) {
            ImGui::Dummy(ImVec2(0, w::Px(8)));
            Paragraph(v.hint, th::TextMuted());
        }
    }
    ImGui::Dummy(ImVec2(0, w::Px(16)));

    // The three steps, ticked off as the load goes.
    const std::string store = g.installed ? std::string(installSourceName(g.source)) : std::string("its store");
    const std::string steps[] = {
        "Press Play with trainer. Paradox starts " + g.entry.name + " through " + store + " and waits for its window.",
        "The trainer loads into the game by itself. If the game is already running, press Load trainer instead.",
        "In the game, press " + MenuKey(g) + " to show or hide the trainer menu.",
    };
    int done = 0, active = -1;   // steps finished, and the one in progress
    if (v.state == State::Busy) {
        done = v.step == PluginStep::Loading ? 1 : 0;
        active = done;
    } else if (v.state == State::Loaded) {
        done = 2;
        active = 2;
    }
    for (int i = 0; i < 3; ++i) {
        const ImVec2 sp = ImGui::GetCursorScreenPos();
        const float numW = w::Px(32);
        const ImVec2 c(sp.x + w::Px(11), sp.y + w::Px(11));
        ImFont* sf = th::F().smallText;
        if (i < done) {
            dl->AddCircleFilled(c, w::Px(11), w::Col(w::Alpha(th::Good(), 0.20f)), 24);
            w::DrawIcon(dl, w::Icon::Check, c, w::Col(th::Good()), w::Px(12));
        } else {
            const bool on = i == active;
            dl->AddCircleFilled(c, w::Px(11), w::Col(on ? th::AccentFill() : w::Alpha(th::Accent(), 0.16f)), 24);
            const std::string num = std::to_string(i + 1);
            dl->AddText(sf, SmallPx(), ImVec2(std::round(c.x - w::TextW(sf, num.c_str()) * 0.5f), std::floor(c.y - SmallPx() * 0.5f)),
                        w::Col(on ? th::AccentInk() : th::Accent()), num.c_str());
        }
        const float h = std::max(w::Px(22), WrappedH(th::F().body, steps[i], iw - numW));
        DrawWrapped(dl, th::F().body, ImVec2(sp.x + numW, sp.y + w::Px(1)), i < done ? th::TextMuted() : th::Text(), steps[i], iw - numW);
        ImGui::Dummy(ImVec2(iw, h + w::Px(10)));
    }
    ImGui::Dummy(ImVec2(0, w::Px(6)));
    Paragraph("The menu and its cheats live inside the game. The trainer keeps its settings and log in its own folder.", th::TextMuted(),
              th::F().smallText);
    if (g.hasPlugin()) {
        ImGui::Dummy(ImVec2(0, w::Px(8)));
        if (w::ButtonIcon("##pluginfolder", w::Icon::Folder, "Open trainer folder", w::ButtonKind::Ghost)) {
            const std::string err = opt_.harness ? std::string("the render harness does not open folders")
                                                 : (platform_.openFolder ? platform_.openFolder(g.pluginDll.parent_path()) : std::string());
            if (!err.empty()) toast("Could not open the folder: " + err);
        }
    }
}

// ---------------------------------------------------------------- game page
void LibraryWindow::drawGamePage(float mw, float mh)
{
    const LibraryGame* g = current();
    if (trainer_.hasFile() && ((g && g->hasTrainer() && trainerGameId_ == g->entry.id) || (!g && gameId_.empty()))) {
        trainer_.drawEmbedded(mw, mh);
        pageRight_ = trainer_.contentRight();
        return;
    }
    if (!g) {
        page_ = Page::Library;
        return;
    }
    const float padX = mw >= w::Px(900) ? w::Px(32) : w::Px(24);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padX, w::Px(24)));
    ImGui::BeginChild("##infopage", ImVec2(mw, mh), ImGuiChildFlags_AlwaysUseWindowPadding, 0);
    ImGui::PopStyleVar();
    pageRight_ = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    drawInfoPage(*g, ImGui::GetContentRegionAvail().x);
    w::EndScrollChild();
}

// Games without an engine trainer: a legacy trainer with its own launcher, a planned trainer, or a
// game added by hand that is not in the catalog.
void LibraryWindow::drawInfoPage(const LibraryGame& g, float width)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 o = ImGui::GetCursorScreenPos();
    const ImVec2 start = ImGui::GetCursorPos();
    {
        // The game's art behind the whole page, as on trainer pages.
        ImGuiWindow* win = ImGui::GetCurrentWindow();
        dl->PushClipRect(win->Pos, ImVec2(win->Pos.x + win->Size.x, win->Pos.y + win->Size.y), false);
        drawBackdrop(dl, g, win->Pos, ImVec2(win->Pos.x + win->Size.x, win->Pos.y + win->Size.y));
        dl->PopClipRect();
    }

    // The same header as a trainer page: cover tile, big title with the buttons on its row, and
    // a row of status tiles under it.
    const float titleH = w::Px(40), bigH = w::Px(40);
    const float coverS = titleH + w::Px(16) + bigH;
    const float coverW = std::round(coverS * 2.0f / 3.0f);   // portrait, so the whole cover shows
    {
        const ImVec2 ca = o, cb(o.x + coverW, o.y + coverS);
        w::RaisedShadow(dl, ca, cb, w::RadiusCard(), 1.0f);
        drawCover(dl, g, ca, cb, w::RadiusCard(), 0, w::Px(22));
        dl->AddRect(ca, cb, w::Col(w::Alpha(kWhite, 0.10f)), w::RadiusCard());
    }

    // Buttons, right: Open game folder (legacy), Play (planned / no trainer, when installed).
    struct Btn {
        std::string id, label;
        bool primary, enabled;
        std::string tip;
        w::Icon icon;
    };
    std::vector<Btn> btns;
    const bool legacy = g.inCatalog && g.entry.status == TrainerStatus::Legacy;
    const bool plug = g.isPlugin();
    const PluginView pv = plug ? pluginView(g) : PluginView{};
    if (g.installed) btns.push_back({"folder", "Open game folder", false, true, "Open " + pathToUtf8(g.installDir.filename()) + " in Explorer.", w::Icon::Folder});
    if (plug) {
        // One main button: start the game with the trainer, load it into a running game, or stop waiting.
        const LaunchTarget t = launchTarget(g);
        if (pv.state == PluginView::State::Busy)
            btns.push_back({"plugin_cancel", "Cancel", false, true, "Stop waiting. Nothing is loaded into the game.", w::Icon::Close});
        else if (pv.state != PluginView::State::Loaded && pv.running)
            btns.push_back({"plugin", "Load trainer", true, pv.state != PluginView::State::Missing, "Load the trainer into the running game.", w::Icon::Download});
        else if (pv.state != PluginView::State::Loaded)
            btns.push_back({"plugin", "Play with trainer", true, pv.state != PluginView::State::Missing && t.kind != LaunchTarget::Kind::None,
                            t.kind != LaunchTarget::Kind::None ? "Start the game through " + t.description + " and load the trainer." : "Not installed.", w::Icon::Play});
    } else if (!legacy) {
        const LaunchTarget t = launchTarget(g);
        btns.push_back({"play", "Play", true, t.kind != LaunchTarget::Kind::None,
                        t.kind != LaunchTarget::Kind::None ? "Start the game through " + t.description + "." : "Not installed.", w::Icon::Play});
    }
    if (g.manual && g.source == InstallSource::Manual)
        btns.insert(btns.begin(), {"remove", "Remove", false, true, "Remove this game from your library list. Nothing is deleted from disk.", w::Icon::Close});
    float buttonsW = 0;
    std::vector<float> bw;
    // One width for the whole group: the widest label decides.
    float groupW = w::Px(120);
    for (const Btn& b : btns) groupW = std::max(groupW, w::ButtonIconW(b.label.c_str()));
    for (size_t i = 0; i < btns.size(); ++i) {
        bw.push_back(groupW);
        buttonsW += groupW + (buttonsW > 0 ? w::GapSm() : 0.0f);
    }
    const float textX = o.x + coverW + w::Px(20);
    const float right = o.x + width;
    // Narrow: the buttons move under the tiles.
    const bool stacked = buttonsW > 0 && right - textX - buttonsW - w::Px(24) < w::Px(220);
    const float textW = std::max(w::Px(120), right - textX - (buttonsW > 0 && !stacked ? buttonsW + w::Px(24) : 0.0f));
    const float top = o.y;
    ImFont* tf = th::F().hero ? th::F().hero : th::F().title;
    // The title, with the favourite star after it (as on a trainer page).
    const float iconD = w::Px(36);
    const float titleMax = std::max(w::Px(80), textW - w::Px(12) - iconD);
    if (w::DrawTextFit(dl, tf, ImVec2(textX, std::floor(top + (titleH - w::FontPx(tf)) * 0.5f)), th::Text(), g.entry.name.c_str(), titleMax) &&
        ImGui::IsMouseHoveringRect(ImVec2(textX, top), ImVec2(textX + titleMax, top + titleH)))
        w::Tooltip(g.entry.name.c_str());
    {
        const bool fav = settings_.favourite(g.entry.id);
        ImGui::SetCursorScreenPos(ImVec2(textX + std::min(w::TextW(tf, g.entry.name.c_str()), titleMax) + w::Px(12), std::round(top + (titleH - iconD) * 0.5f)));
        if (w::IconButton("##info_favourite", fav ? w::Icon::StarFilled : w::Icon::Star,
                          fav ? "Remove from favorites" : "Add to favorites. Favorites come first in your library.", iconD, fav))
            favouriteFlip_ = g.entry.id;
    }

    // Status tiles: the game, its trainer, multiplayer.
    std::vector<w::StatusTile> tiles;
    {
        w::StatusTile t;
        t.id = "game";
        t.label = "Game";
        if (findRunning(running_, g.entry.id)) {
            t.dot = th::Good();
            t.value = "Running";
            t.tip = "This game is running now.";
        } else if (g.installed) {
            t.dot = th::Good();
            t.value = "Installed";
            t.tip = std::string("Found in ") + installSourceName(g.source) + ".";
        } else {
            t.dot = th::TextDim();
            t.value = "Not installed";
            t.tip = "Paradox did not find this game in Steam, Epic Games or GOG. If it is installed somewhere else, add it with Add game in the library.";
        }
        tiles.push_back(t);
    }
    {
        w::StatusTile t;
        t.id = "trainer";
        t.label = "Trainer";
        if (plug) {
            switch (pv.state) {
            case PluginView::State::Loaded: t.dot = th::Good(); t.value = "Loaded"; break;
            case PluginView::State::Busy: t.dot = th::Warn(); t.value = "Loading"; break;
            case PluginView::State::Missing: t.dot = th::Bad(); t.value = "Files missing"; break;
            case PluginView::State::Failed: t.dot = th::Bad(); t.value = "Did not load"; break;
            case PluginView::State::Idle: t.dot = th::Info(); t.value = "Ready"; break;
            }
            t.tip = "This trainer runs inside the game.";
        } else if (legacy) {
            t.dot = th::Info();
            t.value = "Own launcher";
            t.tip = "This trainer comes with its own launcher for now. The steps are below.";
        } else {
            t.dot = th::TextDim();
            t.value = g.inCatalog ? "Planned" : "None yet";
            t.tip = g.inCatalog ? "A trainer for this game is planned." : "Paradox has no trainer for this game yet.";
        }
        tiles.push_back(t);
    }
    if (g.inCatalog) {
        w::StatusTile t;
        t.id = "multiplayer";
        t.label = "Multiplayer";
        t.dot = th::Info();
        t.value = MultiplayerText(g.entry.multiplayer);
        tiles.push_back(t);
    }
    const float tilesH = w::StatusTiles(ImVec2(textX, top + titleH + w::Px(16)), right - textX, tiles);
    float bottom = std::max(top + titleH + w::Px(16) + tilesH, o.y + coverS);
    float ry = top;
    if (stacked) {
        ry = bottom + w::Px(16);
        bottom = ry + bigH;
    }
    float x = stacked ? std::min(right, std::max(o.x + buttonsW, right)) : right;
    for (size_t i = btns.size(); i-- > 0;) {
        const Btn& b = btns[i];
        x -= bw[i];
        ImGui::SetCursorScreenPos(ImVec2(x, ry));
        ImGui::BeginDisabled(!b.enabled);
        const std::string id = "##info_" + b.id;
        const bool pressed = w::ButtonIcon(id.c_str(), b.icon, b.label.c_str(), b.primary ? w::ButtonKind::Primary : w::ButtonKind::Secondary, ImVec2(bw[i], bigH));
        ImGui::EndDisabled();
        if (!b.tip.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_AllowWhenDisabled)) w::Tooltip(b.tip.c_str());
        if (pressed) {
            if (b.id == "play") {
                play(g);
            } else if (b.id == "plugin") {
                startPlugin(g);
            } else if (b.id == "plugin_cancel") {
                plugin_.cancel();
            } else if (b.id == "folder") {
                std::string err = opt_.harness ? std::string("the render harness does not open folders")
                                               : (platform_.openFolder ? platform_.openFolder(g.installDir) : std::string());
                if (!err.empty()) {
                    toast_ = "Could not open the folder: " + err;
                    toastUntil_ = ImGui::GetTime() + 6.0;
                }
            } else if (b.id == "remove") {
                std::vector<ManualGame> list;
                const std::filesystem::path file = manualGamesPath(opt_.settingsRoot);
                if (loadManualGames(file, list)) {
                    const std::string id2 = g.entry.id;
                    std::erase_if(list, [&](const ManualGame& m) { return m.id == id2; });
                    saveManualGames(file, list);
                }
                toast_ = "Removed " + g.entry.name + " from your games.";
                toastUntil_ = ImGui::GetTime() + 6.0;
                detected_ = detectInstalled(opt_.sources, file);
                page_ = Page::Library;
                ImGui::SetCursorPos(start);
                rebuild();   // 'g' is gone after this
                return;
            }
        }
        x -= w::GapSm();
    }
    ImGui::SetCursorPos(start);
    ImGui::Dummy(ImVec2(width, bottom - o.y + w::Px(28)));

    // Cards: what to do (left), about (right column when wide).
    const bool wide = width >= w::Px(860);
    const float sideW = wide ? w::Px(280) : width;
    const float leftW = wide ? width - sideW - w::Gap() : width;
    const float x0 = ImGui::GetCursorPosX(), y0 = ImGui::GetCursorPosY();

    if (w::BeginCard("##howto", ImVec2(leftW, 0))) {
        if (plug) {
            drawPluginCard(g, pv);
        } else if (legacy) {
            w::CardHeader("Uses its own launcher for now", nullptr);
            Paragraph("This trainer still comes with its own launcher. It moves into the Paradox app in a later update. Until then:",
                      th::TextMuted());
            ImGui::Dummy(ImVec2(0, w::Px(12)));
            const char* steps[] = {
                "Download the Supreme Ruler 2030 trainer from the Paradox website's Downloads page and unpack it anywhere.",
                "Run the launcher in that folder. It starts the game through Steam if needed and loads the trainer.",
                "In the game, press Insert to show or hide the trainer menu.",
            };
            int n = 1;
            for (const char* s : steps) {
                const ImVec2 sp = ImGui::GetCursorScreenPos();
                const float iw = ImGui::GetContentRegionAvail().x;
                const float numW = w::Px(28);
                ImDrawList* cdl = ImGui::GetWindowDrawList();
                cdl->AddRectFilled(ImVec2(sp.x, sp.y + w::Px(1)), ImVec2(sp.x + w::Px(20), sp.y + w::Px(21)), w::Col(w::Alpha(th::AccentFill(), 0.28f)), w::RadiusSm());
                const std::string num = std::to_string(n++);
                ImFont* sf = th::F().smallText;
                cdl->AddText(sf, SmallPx(), ImVec2(std::round(sp.x + w::Px(10) - w::TextW(sf, num.c_str()) * 0.5f), std::floor(sp.y + w::Px(11) - SmallPx() * 0.5f)),
                             w::Col(th::Accent()), num.c_str());
                const float h = std::max(w::Px(22), WrappedH(th::F().body, s, iw - numW));
                DrawWrapped(cdl, th::F().body, ImVec2(sp.x + numW, sp.y + w::Px(1)), th::Text(), s, iw - numW);
                ImGui::Dummy(ImVec2(iw, h + w::Px(10)));
            }
        } else if (g.inCatalog) {
            w::CardHeader("No trainer yet", nullptr);
            Paragraph("A trainer for " + g.entry.name + " is planned but not part of this version of Paradox. Play still starts the game.",
                      th::TextMuted());
        } else {
            w::CardHeader("No trainer yet", nullptr);
            Paragraph("Paradox has no trainer for " + g.entry.name + " yet. It stays in your library, and Play starts it from " +
                          pathToUtf8(g.exe.filename()) + ".",
                      th::TextMuted());
        }
    }
    w::EndCard();
    float leftEnd = ImGui::GetCursorPosY();

    if (!g.entry.cheatNames.empty()) {
        ImGui::Dummy(ImVec2(0, w::Gap()));
        ImGui::SetCursorPosX(x0);
        if (w::BeginCard("##features", ImVec2(leftW, 0))) {
            const std::string hint = std::to_string(g.entry.cheatNames.size()) + " features";
            w::CardHeader(legacy || plug ? "What the trainer does" : "Planned features", hint.c_str());
            const float iw = ImGui::GetContentRegionAvail().x;
            const int cols = iw >= w::Px(560) ? 3 : (iw >= w::Px(340) ? 2 : 1);
            const float colW = std::floor((iw - w::Px(16) * static_cast<float>(cols - 1)) / static_cast<float>(cols));
            const ImVec2 lp = ImGui::GetCursorScreenPos();
            ImDrawList* cdl = ImGui::GetWindowDrawList();
            const size_t n = g.entry.cheatNames.size();
            const size_t perCol = (n + static_cast<size_t>(cols) - 1) / static_cast<size_t>(cols);
            const float rowH = w::Px(26);
            for (size_t i = 0; i < n; ++i) {
                const float cx = lp.x + static_cast<float>(i / perCol) * (colW + w::Px(16));
                const float cy = lp.y + static_cast<float>(i % perCol) * rowH;
                w::StatusDot(cdl, ImVec2(cx + w::Px(4), cy + rowH * 0.5f), w::Alpha(th::Accent(), 0.8f), 3.0f);
                w::DrawTextFit(cdl, th::F().body, ImVec2(cx + w::Px(16), std::floor(cy + (rowH - w::FontPx(th::F().body)) * 0.5f)), th::Text(),
                               g.entry.cheatNames[i].c_str(), colW - w::Px(16));
            }
            ImGui::Dummy(ImVec2(iw, static_cast<float>(perCol) * rowH));
        }
        w::EndCard();
        leftEnd = ImGui::GetCursorPosY();
    }

    ImGui::SetCursorPos(wide ? ImVec2(x0 + leftW + w::Gap(), y0) : ImVec2(x0, leftEnd + w::Gap()));
    if (w::BeginCard("##about", ImVec2(sideW, 0))) {
        w::CardHeader(g.inCatalog ? "About this trainer" : "About this game", nullptr);
        // Facts the header's tiles do not already show (status and multiplayer are there).
        int rows = 0;
        auto fact = [&](const char* key, const std::string& value, const std::string& tip = {}) {
            w::InfoRow(key, value.c_str(), tip.c_str(), rows++ > 0);
        };
        if (g.inCatalog) {
            if (!g.entry.version.empty()) fact("Version", g.entry.version);
            if (!g.entry.updated.empty()) fact("Updated", w::ShortDate(g.entry.updated));
            if (!g.entry.author.empty()) fact("Author", g.entry.author);
            if (g.entry.cheats > 0) fact("Cheats", std::to_string(g.entry.cheats));
            if (plug) {
                fact("Runs", "Inside the game");
                fact("Menu key", MenuKey(g));
            }
            if (!g.installed) fact("Store", StoreText(g));
        }
        if (g.installed) fact("Installed from", std::string(installSourceName(g.source)), pathToUtf8(g.installDir));
        else if (!g.inCatalog) fact("Installed", "No");
        if (!g.entry.summary.empty()) {
            ImGui::Dummy(ImVec2(0, w::Px(8)));
            Paragraph(g.entry.summary, th::TextMuted(), th::F().smallText);
        }
    }
    w::EndCard();
    ImGui::Dummy(ImVec2(0, w::Gap()));
    ImGui::SetCursorPosX(wide ? x0 + leftW + w::Gap() : x0);
    drawPlayTimeCard(g, sideW);
    const float end = std::max(leftEnd, ImGui::GetCursorPosY());
    ImGui::SetCursorPos(ImVec2(x0, y0));
    ImGui::Dummy(ImVec2(width, end - y0));
}

// ---------------------------------------------------------------- updates and settings
void LibraryWindow::drawUpdates(float mw, float mh)
{
    const float padX = mw >= w::Px(900) ? w::Px(32) : w::Px(24);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padX, w::Px(24)));
    ImGui::BeginChild("##updates", ImVec2(mw, mh), ImGuiChildFlags_AlwaysUseWindowPadding, 0);
    ImGui::PopStyleVar();
    const float cw = ImGui::GetContentRegionAvail().x;
    drawPageTitle("Updates", "Trainer and app updates");
    ImGui::Dummy(ImVec2(0, w::Px(24)));
    drawUpdateCard(std::min(cw, w::Px(640)));

    // The trainers for the user's own games, with the version this copy of Paradox carries.
    const bool dev = opt_.devArg || settings_.dev;
    std::vector<const LibraryGame*> mine;
    for (const LibraryGame& g : games_)
        if (ownedInLibrary(g, dev) && g.inCatalog && (g.usable() || g.entry.status == TrainerStatus::Legacy)) mine.push_back(&g);
    if (!mine.empty()) {
        ImGui::Dummy(ImVec2(0, w::Gap()));
        if (w::BeginCard("##yourtrainers", ImVec2(std::min(cw, w::Px(640)), 0))) {
            const std::string n = std::to_string(mine.size());
            w::CardHeader("Your trainers", n.c_str());
            ImDrawList* dl = ImGui::GetWindowDrawList();
            ImFont* bf = th::F().body;
            ImFont* sf = th::F().smallText;
            const float spx = SmallPx();
            const float iw = ImGui::GetContentRegionAvail().x;
            const float rowH = w::Px(44);
            const float dateW = w::TextW(sf, "Updated 00 Mmm 0000"), verW = w::Px(88);
            const bool showDate = iw >= w::Px(420);
            for (size_t i = 0; i < mine.size(); ++i) {
                const LibraryGame& g = *mine[i];
                const ImVec2 o = ImGui::GetCursorScreenPos();
                ImGui::PushID(static_cast<int>(i));
                const bool clicked = ImGui::InvisibleButton("##trainerrow", ImVec2(iw, rowH));
                ImGui::PopID();
                const bool hov = ImGui::IsItemHovered();
                if (i > 0) w::FadeLine(dl, o.x, o.x + iw, o.y + 0.5f, w::Col(w::Alpha(th::Border(), 0.6f)));
                if (hov) dl->AddRectFilled(ImVec2(o.x - w::Px(8), o.y + 1), ImVec2(o.x + iw + w::Px(8), o.y + rowH), w::Col(w::Alpha(th::Surface2(), 0.55f)), w::RadiusSm());
                // Cover thumb, name, then version and date in their own columns.
                const float th3 = w::Px(32), tw3 = w::Px(24);
                const ImVec2 ta(o.x, o.y + std::round((rowH - th3) * 0.5f));
                drawCover(dl, g, ta, ImVec2(ta.x + tw3, ta.y + th3), w::RadiusSm(), 0);
                const float right = (showDate ? dateW + w::Px(24) : 0.0f) + verW;
                const float nx = ta.x + tw3 + w::Px(12);
                w::DrawTextFit(dl, bf, ImVec2(nx, std::floor(o.y + (rowH - w::FontPx(bf)) * 0.5f)), th::Text(), g.entry.name.c_str(), o.x + iw - right - w::Px(16) - nx);
                const float ty = std::floor(o.y + (rowH - spx) * 0.5f);
                const std::string ver = g.entry.version.empty() ? std::string("-") : "Version " + g.entry.version;
                const float vx = o.x + iw - right;
                dl->AddText(sf, spx, ImVec2(vx, ty), w::Col(th::Text()), ver.c_str());
                if (showDate && !g.entry.updated.empty())
                    dl->AddText(sf, spx, ImVec2(o.x + iw - dateW, ty), w::Col(th::TextMuted()), ("Updated " + w::ShortDate(g.entry.updated)).c_str());
                if (hov) {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
                        w::Tooltip((ver + (g.entry.updated.empty() ? std::string() : ", updated " + g.entry.updated) + ". Click to open it.").c_str());
                }
                if (clicked) {
                    openGame(g.entry.id);
                    break;
                }
            }
        }
        w::EndCard();
    }
    w::EndScrollChild();
}

// The app's own update: what the check found and the one thing to do about it.
void LibraryWindow::drawUpdateCard(float width)
{
    const UpdateStatus s = updater_.status();
    const bool canCheck = static_cast<bool>(platform_.updateOps.get) && !opt_.noUpdate;
    const bool dev = opt_.devArg || settings_.dev;
    const std::string latest = "Paradox " + versionText(s.latest);
    const auto mb = [](uint64_t bytes) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.1f", static_cast<double>(bytes) / (1024.0 * 1024.0));
        return std::string(buf);
    };
    if (w::BeginCard("##updatescard", ImVec2(width, 0))) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        {
            const ImVec2 o = ImGui::GetCursorScreenPos();
            const float tile = w::Px(48);
            w::GridField(dl, o, ImVec2(o.x + tile, o.y + tile), w::Radius(), w::Px(8));
            const bool good = s.step == UpdateStep::UpToDate;
            w::DrawIcon(dl, good ? w::Icon::Check : w::Icon::Download, ImVec2(o.x + tile * 0.5f, o.y + tile * 0.5f),
                        w::Col(s.step == UpdateStep::Failed ? th::Warn() : good ? th::Good() : th::Accent()), w::Px(20));
            ImGui::Dummy(ImVec2(tile, tile + w::Px(16)));
        }
        std::string head, text;
        switch (s.step) {
        case UpdateStep::Idle:
            head = "Updates";
            text = canCheck ? "Paradox has not looked for a newer version since it started." : "This copy of Paradox does not look for updates.";
            break;
        case UpdateStep::Checking:
            head = "Checking for updates";
            text = "Asking for the newest version.";
            break;
        case UpdateStep::UpToDate:
            head = "Paradox is up to date";
            text = "You have the newest version. Trainers come with the app, so they are up to date too.";
            break;
        case UpdateStep::Available:
            head = latest + " is out";
            text = opt_.installed ? "Download it here and Paradox installs it for you."
                                  : "This copy was not set up by the installer, so it cannot replace itself. The new installer is on the download page.";
            break;
        case UpdateStep::Downloading:
            head = "Downloading " + latest;
            text = s.total ? mb(s.got) + " of " + mb(s.total) + " MB" : std::string("Starting the download");
            break;
        case UpdateStep::Ready:
            head = latest + " is ready";
            text = settings_.autoUpdate ? "It installs by itself the next time Paradox starts. To have it now, restart: every open Paradox closes and the new "
                                          "version opens. Cheats that are on turn off while it is closed."
                                        : "Restart to install it: every open Paradox closes and the new version opens. Cheats that are on turn off while it is closed.";
            break;
        case UpdateStep::Failed:
            head = "The update check did not work";
            text = s.message + ".";
            break;
        }
        w::CardHeader(head.c_str(), nullptr);
        Paragraph(text, th::TextMuted());
        if (s.step == UpdateStep::Downloading) {
            ImGui::Dummy(ImVec2(0, w::Px(4)));
            const ImVec2 o = ImGui::GetCursorScreenPos();
            const float bw = ImGui::GetContentRegionAvail().x, bh = w::Px(6);
            const float part = s.total ? std::clamp(static_cast<float>(static_cast<double>(s.got) / static_cast<double>(s.total)), 0.0f, 1.0f) : 0.0f;
            dl->AddRectFilled(o, ImVec2(o.x + bw, o.y + bh), w::Col(th::Surface2()), bh * 0.5f);
            if (part > 0.0f) dl->AddRectFilled(o, ImVec2(o.x + std::max(bh, bw * part), o.y + bh), w::Col(th::Accent()), bh * 0.5f);
            ImGui::Dummy(ImVec2(bw, bh));
        }
        if (s.step == UpdateStep::Ready && failedUpdate_.valid && compareVersions(failedUpdate_, version_) > 0) {
            ImGui::Dummy(ImVec2(0, w::Px(4)));
            Paragraph("Paradox " + versionText(failedUpdate_) + " did not install last time. Restart and update to try again.", th::Warn());
        }
        if (!updateError_.empty()) {
            ImGui::Dummy(ImVec2(0, w::Px(4)));
            Paragraph(updateError_, th::Bad());
        }
        // The one thing to do next.
        const bool busy = s.step == UpdateStep::Checking || s.step == UpdateStep::Downloading;
        if (!busy) {
            ImGui::Dummy(ImVec2(0, w::Px(12)));
            if (s.step == UpdateStep::Ready) {
                if (w::Button("Restart and update", w::ButtonKind::Primary)) installUpdate();
                ImGui::SameLine(0, w::Px(8));
                if (w::Button("What changed", w::ButtonKind::Ghost) && platform_.openUrl) platform_.openUrl(kChangelogUrl);
            } else if (s.step == UpdateStep::Available) {
                if (opt_.installed) {
                    if (w::Button("Download update", w::ButtonKind::Primary)) checkForUpdates(true);
                } else if (w::Button("Open the download page", w::ButtonKind::Primary) && platform_.openUrl) {
                    platform_.openUrl(kDownloadPageUrl);
                }
                ImGui::SameLine(0, w::Px(8));
                if (w::Button("What changed", w::ButtonKind::Ghost) && platform_.openUrl) platform_.openUrl(kChangelogUrl);
            } else if (canCheck || opt_.harness) {
                const char* label = s.step == UpdateStep::Failed ? "Try again" : "Check for updates";
                if (w::Button(label, s.step == UpdateStep::Failed ? w::ButtonKind::Primary : w::ButtonKind::Secondary)) checkForUpdates(true);
            }
        }
        ImGui::Dummy(ImVec2(0, w::Px(12)));
        KeyValue("This version", "Paradox " PARADOX_APP_VERSION);
        KeyValue("Automatic updates", settings_.autoUpdate ? "On" : "Off", "Change this in Settings.");
        if (dev)
            KeyValue("Catalog", catalog_.updated.empty() ? std::string("not loaded") : catalog_.updated + ", " + std::to_string(catalog_.games.size()) + " entries");
    }
    w::EndCard();
}

void LibraryWindow::drawSettings(float mw, float mh)
{
    const float padX = mw >= w::Px(900) ? w::Px(32) : w::Px(24);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padX, w::Px(24)));
    ImGui::BeginChild("##settings", ImVec2(mw, mh), ImGuiChildFlags_AlwaysUseWindowPadding, 0);
    ImGui::PopStyleVar();
    const float cw = std::min(ImGui::GetContentRegionAvail().x, w::Px(720));
    const float availW = ImGui::GetContentRegionAvail().x;
    drawPageTitle("Settings", "How Paradox starts, looks and finds your games");
    ImGui::Dummy(ImVec2(0, w::Px(24)));
    // Where each card starts, for the section list on the right.
    struct Section {
        const char* label;
        float y;
    };
    std::vector<Section> sections;
    const float firstY = ImGui::GetCursorPosY();
    auto mark = [&](const char* label) { sections.push_back({label, ImGui::GetCursorPosY()}); };
    // Between two settings in a card: a hairline with 12 px of air on each side.
    auto divider = [] {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float iw = ImGui::GetContentRegionAvail().x;
        const float y = p.y + w::Px(12) + 0.5f;
        w::FadeLine(ImGui::GetWindowDrawList(), p.x, p.x + iw, y, w::Col(th::RowLine()));
        ImGui::Dummy(ImVec2(iw, w::Px(24)));
    };

    // What most people come here for first; the folder and developer mode are at the end.
    mark("General");
    if (w::BeginCard("##general", ImVec2(cw, 0))) {
        w::CardHeader("General", nullptr);
        drawSettingToggle("##autoopen", "Open the trainer when a game starts",
                          "When a game with a trainer starts, its page opens and the trainer attaches. Paradox only looks at the names "
                          "of running programs to notice it.",
                          settings_.autoOpenTrainer, false, [this] {
                              settings_.autoOpenTrainer = !settings_.autoOpenTrainer;
                              saveSettings();
                          });
        divider();
        drawSettingToggle("##hotkeysounds", "Hotkey sounds",
                          "A short tone when a hotkey turns a cheat on or off, and a lower one when the key could not do anything. "
                          "Clicks in Paradox stay silent.",
                          settings_.hotkeySounds, false, [this] {
                              settings_.hotkeySounds = !settings_.hotkeySounds;
                              saveSettings();
                              trainer_.setHotkeySounds(settings_.hotkeySounds);
                          });
        divider();
        drawSettingToggle("##covers", "Download cover art", "If Steam has no cover saved on this PC, Paradox fetches it once from Steam's image "
                          "server. Only the game's Steam number is sent.",
                          settings_.downloadCovers, false, [this] {
                              settings_.downloadCovers = !settings_.downloadCovers;
                              saveSettings();
                              if (settings_.downloadCovers) resolveCovers();
                          });
        divider();
        drawSettingToggle("##autoupdate", "Update automatically",
                          "When Paradox starts it looks for a newer version, downloads it and installs it the next time it starts. "
                          "Nothing about you or your PC is sent.",
                          settings_.autoUpdate, false, [this] {
                              settings_.autoUpdate = !settings_.autoUpdate;
                              saveSettings();
                              if (settings_.autoUpdate) checkForUpdates(true);
                          });
        divider();
        {
            // Quick start guides: nothing to switch, only guides to bring back.
            const bool none = settings_.tipsSeen.empty();
            const std::string desc = none ? std::string("Every trainer shows a short guide the first time it attaches.")
                                          : "Hidden for " + std::to_string(settings_.tipsSeen.size()) + (settings_.tipsSeen.size() == 1 ? " game." : " games.");
            const float iw = ImGui::GetContentRegionAvail().x;
            const ImVec2 p = ImGui::GetCursorScreenPos();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const float bw = w::ButtonW("Show again");
            const float textW = iw - bw - w::Px(16);
            dl->AddText(th::F().body, w::FontPx(th::F().body), p, w::Col(th::Text()), "Quick start guides");
            DrawWrapped(dl, th::F().smallText, ImVec2(p.x, p.y + w::Px(22)), th::TextMuted(), desc, textW);
            const float rowH = std::max(w::ControlH(), w::Px(22) + WrappedH(th::F().smallText, desc, textW));
            ImGui::SetCursorScreenPos(ImVec2(p.x + iw - bw, p.y + std::round((rowH - w::ControlH()) * 0.5f)));
            ImGui::BeginDisabled(none);
            if (w::Button("Show again", w::ButtonKind::Secondary, ImVec2(bw, 0))) {
                settings_.tipsSeen.clear();
                saveSettings();
            }
            ImGui::EndDisabled();
            ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + rowH));
            ImGui::Dummy(ImVec2(iw, 0));
        }
    }
    w::EndCard();
    ImGui::Dummy(ImVec2(0, w::Gap()));

    mark("Appearance");
    if (w::BeginCard("##appearance", ImVec2(cw, 0))) {
        w::CardHeader("Appearance", nullptr);
        drawSettingToggle("##startanim", "Startup animation", "A short animation when Paradox opens. Click to skip it.",
                          settings_.startupAnimation, false, [this] {
                              settings_.startupAnimation = !settings_.startupAnimation;
                              saveSettings();
                          });
        divider();
        drawSettingToggle("##bganim", "Background animation", "The lights behind the window drift slowly. Turn it off for a still background.",
                          settings_.backgroundAnimation, false, [this] {
                              settings_.backgroundAnimation = !settings_.backgroundAnimation;
                              saveSettings();
                          });
        ImGui::Dummy(ImVec2(0, w::Px(12)));
        Paragraph("Both also stay off while animations are turned off in Windows.", th::TextDim(), th::F().smallText);
        divider();
        drawSettingToggle("##fit", "Fit to window", "Text and controls grow in a large window and shrink in a small one. Off keeps one size.",
                          settings_.fitToWindow, false, [this] {
                              settings_.fitToWindow = !settings_.fitToWindow;
                              saveSettings();
                          });
    }
    w::EndCard();
    ImGui::Dummy(ImVec2(0, w::Gap()));

    mark("Window and startup");
    if (w::BeginCard("##window", ImVec2(cw, 0))) {
        w::CardHeader("Window and startup", nullptr);
        drawSettingToggle("##mintray", "Minimize to the notification area",
                          "Minimizing hides Paradox next to the clock instead of the taskbar. Click its icon there to bring it back.",
                          settings_.minimizeToTray, false, [this] {
                              settings_.minimizeToTray = !settings_.minimizeToTray;
                              saveSettings();
                          });
        divider();
        drawSettingToggle("##closetray", "Keep running when the window is closed",
                          "Closing the window leaves Paradox in the notification area, so cheats that are on and their hotkeys keep "
                          "working. Quit from its icon's menu.",
                          settings_.closeToTray, false, [this] {
                              settings_.closeToTray = !settings_.closeToTray;
                              saveSettings();
                          });
        divider();
        drawSettingToggle("##startwin", "Start with Windows",
                          "Paradox starts minimized when you sign in to Windows, ready to notice your games. It is added to your own "
                          "startup list only.",
                          settings_.startWithWindows, false, [this] {
                              const bool on = !settings_.startWithWindows;
                              std::string err = opt_.harness ? std::string() : std::string("not available");
                              if (!opt_.harness && platform_.setStartWithWindows) err = platform_.setStartWithWindows(on);
                              if (!err.empty()) {
                                  toast("Could not change the startup list: " + err);
                                  return;
                              }
                              settings_.startWithWindows = on;
                              saveSettings();
                          });
        divider();
        drawSettingToggle("##startmin", "Start minimized",
                          "Paradox opens minimized, without the startup animation. With an option above on, it opens in the notification area.",
                          settings_.startMinimized, false, [this] {
                              settings_.startMinimized = !settings_.startMinimized;
                              saveSettings();
                          });
    }
    w::EndCard();
    ImGui::Dummy(ImVec2(0, w::Gap()));

    mark("Game detection");
    if (w::BeginCard("##detect", ImVec2(cw, 0))) {
        w::CardHeader("Game detection", nullptr);
        Paragraph("Where Paradox looks for your games. It only reads these lists; it changes nothing in them.", th::TextMuted(), th::F().smallText);
        ImGui::Dummy(ImVec2(0, w::Px(4)));
        auto count = [](size_t n, const char* one, const char* many) { return std::to_string(n) + " " + (n == 1 ? one : many); };
        size_t manualInstalled = 0;
        for (const ManualGame& m : detected_.manual) {
            std::error_code ec;
            manualInstalled += std::filesystem::exists(m.exe, ec) ? 1 : 0;
        }
        int rows = 0;
        auto fact = [&](const char* key, const std::string& value, const std::string& tip = {}) {
            w::InfoRow(key, value.c_str(), tip.c_str(), rows++ > 0);
        };
        fact("Steam", !opt_.sources.steam ? std::string("Off") : detected_.steamRoot.empty() ? std::string("Not found")
                                                                                       : count(detected_.steamLibraries.size(), "library", "libraries"));
        fact("Epic Games", !opt_.sources.epic ? std::string("Off") : count(detected_.epic.size(), "install", "installs"));
        fact("GOG", !opt_.sources.gog ? std::string("Off") : count(detected_.gog.size(), "install", "installs"));
        fact("Added by you", count(detected_.manual.size(), "game", "games") + (manualInstalled < detected_.manual.size() ? ", some missing" : ""));
        if (opt_.devArg || settings_.dev)
            fact("Catalog", catalogError_.empty() ? count(catalog_.games.size(), "entry", "entries") : "Not loaded", pathToUtf8(catalog_.file));
        fact("Running now", running_.empty() ? std::string("None of your games") : running_.front().name +
             (running_.size() > 1 ? " and " + std::to_string(running_.size() - 1) + " more" : std::string()));
        if (!detected_.problems.empty() || !catalog_.warnings.empty()) ImGui::Dummy(ImVec2(0, w::Px(8)));
        for (const std::string& pr : detected_.problems) Paragraph(pr, th::Warn(), th::F().smallText);
        for (const std::string& wn : catalog_.warnings) Paragraph("Catalog: " + wn, th::Warn(), th::F().smallText);
        ImGui::Dummy(ImVec2(0, w::Px(12)));
        if (w::Button("Scan again")) {
            reload();
            if (watcher_) watcher_->pollNow();
            updateRunning();
        }
    }
    w::EndCard();
    ImGui::Dummy(ImVec2(0, w::Gap()));

    mark("Settings folder");
    if (w::BeginCard("##folder", ImVec2(cw, 0))) {
        w::CardHeader("Settings folder", nullptr);
        Paragraph("Your hotkeys, the games you added and these settings are saved here.", th::TextMuted(), th::F().smallText);
        ImGui::Dummy(ImVec2(0, w::Px(12)));
        const float iw = ImGui::GetContentRegionAvail().x;
        const float bw = w::ButtonIconW("Open folder");
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        w::InsetField(dl, p, ImVec2(p.x + iw - bw - w::GapSm(), p.y + w::ControlH()), ImGui::GetStyle().FrameRounding);
        const std::string folder = pathToUtf8(opt_.settingsRoot);
        ImFont* ff = th::F().body;
        const std::string shown = w::MiddleEllipsis(ff, folder.c_str(), iw - bw - w::GapSm() - w::Px(24));
        dl->AddText(ff, w::FontPx(ff), ImVec2(p.x + w::Px(12), std::floor(p.y + (w::ControlH() - w::FontPx(ff)) * 0.5f)),
                    w::Col(th::TextMuted()), shown.c_str());
        if (ImGui::IsMouseHoveringRect(p, ImVec2(p.x + iw - bw, p.y + w::ControlH()))) w::Tooltip(folder.c_str());
        ImGui::SetCursorScreenPos(ImVec2(p.x + iw - bw, p.y));
        if (w::ButtonIcon("##openfolder", w::Icon::Folder, "Open folder", w::ButtonKind::Secondary, ImVec2(bw, 0))) {
            std::error_code ec;
            std::filesystem::create_directories(opt_.settingsRoot, ec);
            const std::string err = opt_.harness ? std::string() : (platform_.openFolder ? platform_.openFolder(opt_.settingsRoot) : std::string());
            if (!err.empty()) {
                toast_ = "Could not open the folder: " + err;
                toastUntil_ = ImGui::GetTime() + 6.0;
            }
        }
        if (!settingsError_.empty()) {
            ImGui::Dummy(ImVec2(0, w::Px(8)));
            Paragraph(settingsError_, th::Warn(), th::F().smallText);
        }
    }
    w::EndCard();
    ImGui::Dummy(ImVec2(0, w::Gap()));

    mark("Developer mode");
    if (w::BeginCard("##dev", ImVec2(cw, 0))) {
        w::CardHeader("Developer mode", nullptr);
        drawSettingToggle("##devtoggle", "Show developer details",
                          opt_.devArg ? std::string("On because Paradox was started with --dev.")
                                      : std::string("Lists trainers meant for testing and shows technical details on game pages. Most people can leave this off."),
                          opt_.devArg || settings_.dev, opt_.devArg, [this] { setDev(!settings_.dev); });
    }
    w::EndCard();

    // Section list, right of the cards when there is room: it stays in view and scrolls to a card.
    const float railW = w::Px(176);
    if (availW >= cw + w::Px(40) + railW && ImGui::GetScrollMaxY() > 0.0f) {
        const float endY = ImGui::GetCursorPosY();
        const float scroll = ImGui::GetScrollY(), maxScroll = ImGui::GetScrollMaxY();
        // The section in view: the last one that starts above the upper third; the last one at the end.
        size_t active = 0;
        for (size_t i = 0; i < sections.size(); ++i)
            if (sections[i].y <= scroll + w::Px(160)) active = i;
        if (scroll >= maxScroll - 1.0f) active = sections.size() - 1;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImFont* sf = th::F().smallText;
        const float spx = SmallPx();
        const float itemH = w::Px(28);
        const ImVec2 wp = ImGui::GetWindowPos();
        const float rx = wp.x + ImGui::GetStyle().WindowPadding.x + cw + w::Px(40);
        float ry = wp.y + firstY;   // screen space: fixed while the page scrolls
        dl->AddText(sf, spx, ImVec2(rx + w::Px(14), std::floor(ry + (w::Px(20) - spx) * 0.5f)), w::Col(th::TextDim()), "On this page");
        ry += w::Px(28);
        w::FadeLineV(dl, rx + 0.5f, ry, ry + itemH * static_cast<float>(sections.size()), w::Col(th::Border()));
        for (size_t i = 0; i < sections.size(); ++i) {
            ImGui::SetCursorScreenPos(ImVec2(rx, ry));
            ImGui::PushID(static_cast<int>(i));
            const bool clicked = ImGui::InvisibleButton("##section", ImVec2(railW, itemH));
            ImGui::PopID();
            const bool hov = ImGui::IsItemHovered();
            const bool on = i == active;
            if (on) dl->AddRectFilled(ImVec2(rx, ry + w::Px(4)), ImVec2(rx + w::Px(2), ry + itemH - w::Px(4)), w::Col(th::Accent()), 1.0f);
            dl->AddText(sf, spx, ImVec2(rx + w::Px(14), std::floor(ry + (itemH - spx) * 0.5f)),
                        w::Col(on || hov ? th::Text() : th::TextMuted()), sections[i].label);
            if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            if (clicked) settingsScrollTo_ = std::min(maxScroll, std::max(0.0f, sections[i].y - firstY));
            ry += itemH;
        }
        ImGui::SetCursorPosY(endY);
        ImGui::Dummy(ImVec2(0, 0));
        // Glide to the chosen card; the wheel or a drag takes over at once.
        if (settingsScrollTo_ >= 0.0f) {
            const ImGuiIO& io = ImGui::GetIO();
            const float target = std::min(settingsScrollTo_, maxScroll);
            const float next = opt_.harness ? target : scroll + (target - scroll) * std::min(1.0f, io.DeltaTime * 14.0f);
            if (io.MouseWheel != 0.0f || std::fabs(target - next) < 0.75f) {
                if (io.MouseWheel == 0.0f) ImGui::SetScrollY(target);
                settingsScrollTo_ = -1.0f;
            } else {
                ImGui::SetScrollY(next);
            }
        }
    } else {
        settingsScrollTo_ = -1.0f;
    }
    w::EndScrollChild();
}

}  // namespace paradox::app

namespace paradox::app {

void LibraryWindow::drawCredits(float mw, float mh)
{
    const float padX = mw >= w::Px(900) ? w::Px(32) : w::Px(24);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padX, w::Px(24)));
    ImGui::BeginChild("##credits", ImVec2(mw, mh), ImGuiChildFlags_AlwaysUseWindowPadding, 0);
    ImGui::PopStyleVar();
    const float cw = std::min(ImGui::GetContentRegionAvail().x, w::Px(720));
    drawPageTitle("Credits", "Who makes Paradox, and the software it is built with");
    ImGui::Dummy(ImVec2(0, w::Px(24)));

    if (w::BeginCard("##made", ImVec2(cw, 0))) {
        w::CardHeader("Paradox", "v" PARADOX_APP_VERSION);
        Paragraph("The Paradox app, its engine and its trainers are made by thefarawaydev.", th::Text());
        ImGui::Dummy(ImVec2(0, w::Px(4)));
        Paragraph("Paradox is free. It does not show ads and does not need an account.", th::TextMuted(), th::F().smallText);
    }
    w::EndCard();
    ImGui::Dummy(ImVec2(0, w::Gap()));

    if (w::BeginCard("##authors", ImVec2(cw, 0))) {
        size_t n = 0;
        for (const CatalogEntry& e : catalog_.games) n += e.hidden ? 0 : 1;
        w::CardHeader("Trainer authors", n == 0 ? nullptr : (std::to_string(n) + (n == 1 ? " game" : " games")).c_str());
        if (n == 0) Paragraph(catalogError_.empty() ? "The catalog lists no trainers." : "The catalog is not loaded.", th::TextMuted());
        std::vector<const CatalogEntry*> list;
        for (const CatalogEntry& e : catalog_.games)
            if (!e.hidden) list.push_back(&e);
        std::sort(list.begin(), list.end(), [](const CatalogEntry* a, const CatalogEntry* b) { return a->name < b->name; });
        for (const CatalogEntry* e : list) KeyValue(e->name.c_str(), e->author.empty() ? std::string("Unknown") : e->author);
    }
    w::EndCard();
    ImGui::Dummy(ImVec2(0, w::Gap()));

    if (w::BeginCard("##thirdparty", ImVec2(cw, 0))) {
        w::CardHeader("Third-party software", nullptr);
        KeyValue("Dear ImGui", "MIT License");
        Paragraph("Copyright (c) 2014-2025 Omar Cornut. The user interface of this app is drawn with Dear ImGui.", th::TextMuted(), th::F().smallText);
        ImGui::Dummy(ImVec2(0, w::Px(12)));
        if (!imguiLicense_) {
            // Shipped next to the exe by the build (licenses\imgui.txt).
            imguiLicense_ = std::string();
            const auto file = defaultCatalogPath().parent_path().parent_path() / L"licenses" / L"imgui.txt";
            if (std::ifstream in(file, std::ios::binary); in) {
                std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
                while (!text.empty() && text.back() == '\n') text.pop_back();
                // Reflow: single line breaks become spaces, blank lines stay paragraph breaks.
                std::string flowed;
                for (size_t i = 0; i < text.size(); ++i) {
                    if (text[i] == '\n' && i + 1 < text.size() && text[i + 1] != '\n' && (i == 0 || text[i - 1] != '\n')) flowed += ' ';
                    else flowed += text[i];
                }
                imguiLicense_ = std::move(flowed);
            }
        }
        const std::string& lic = imguiLicense_->empty() ? std::string("The license file (licenses\\imgui.txt next to Paradox.exe) is missing. "
                                                                      "Dear ImGui is published under the MIT License.")
                                                        : *imguiLicense_;
        ImFont* mf = th::F().smallText;
        const float iw = ImGui::GetContentRegionAvail().x;
        const float pad = w::Px(12);
        const float textW = iw - pad * 2;
        const float textH = WrappedH(mf, lic, textW);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        w::InsetField(dl, p, ImVec2(p.x + iw, p.y + textH + pad * 2), w::Radius());
        DrawWrapped(dl, mf, ImVec2(p.x + pad, p.y + pad), th::TextMuted(), lic, textW);
        ImGui::Dummy(ImVec2(iw, textH + pad * 2));
    }
    w::EndCard();
    ImGui::Dummy(ImVec2(0, w::Gap()));

    if (w::BeginCard("##trademarks", ImVec2(cw, 0))) {
        w::CardHeader("Games and trademarks", nullptr);
        Paragraph("Game names and trademarks belong to their owners. Paradox is not affiliated with any game publisher.", th::TextMuted());
    }
    w::EndCard();
    ImGui::Dummy(ImVec2(0, w::Px(8)));
    w::EndScrollChild();
}

}  // namespace paradox::app

namespace paradox::app {

// ============================================================================ helpers shared by the pages
void LibraryWindow::bumpNotice()
{
    if (toast_.empty() || (toast_ == noticeSeen_ && toastUntil_ == noticeSeenUntil_)) return;
    noticeSeen_ = toast_;
    noticeSeenUntil_ = toastUntil_;
    ++noticeSerial_;
}

void LibraryWindow::tick()
{
    updateRunning();
    trackPlayTime();
    pollPlugin();
    pollCovers();
    pollUpdate();
    if (trainer_.hasFile()) trainer_.pollNow();
    bumpNotice();
}

void LibraryWindow::toast(const std::string& text, double seconds)
{
    toast_ = text;
    toastUntil_ = ImGui::GetTime() + seconds;
}

void LibraryWindow::saveSettings()
{
    std::string err;
    if (!saveAppSettings(appSettingsPath(opt_.settingsRoot), settings_, &err)) settingsError_ = "Cannot save settings: " + err;
    else settingsError_.clear();
}

// ============================================================================ favourites and play time
void LibraryWindow::setFavourite(const std::string& gameId, bool on)
{
    if (!settings_.setFavourite(gameId, on)) return;
    saveSettings();
    // Back to the usual order, then the favourites to the front.
    sortLibrary(games_);
    favouritesFirst(games_, settings_.favourites);
    cardHover_.clear();
    if (page_ == Page::Game) syncChrome();
}

void LibraryWindow::trackPlayTime()
{
    if (opt_.harness) return;   // the render harness shows what is saved; it counts and writes nothing
    const auto now = std::chrono::steady_clock::now();
    if (now - lastPlayStep_ < std::chrono::seconds(1)) return;
    lastPlayStep_ = now;
    const int64_t ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
    std::vector<std::string> ids;
    for (const RunningGame& r : running_) ids.push_back(r.gameId);
    if (!playTimes_.advance(ids, ms, localDate())) return;
    std::string err;
    if (!savePlayTimes(playTimePath(opt_.settingsRoot), playTimes_, &err)) settingsError_ = "Cannot save play time: " + err;
    playTimes_.markSaved(ms);
}

// What Paradox has counted for a game. The wording keeps it apart from the store's own total.
void LibraryWindow::drawPlayTimeCard(const LibraryGame& g, float width)
{
    if (w::BeginCard("##playtime", ImVec2(width, 0))) {
        w::CardHeader("Play time", "counted by Paradox");
        const PlayRecord rec = playTimes_.get(g.entry.id);
        const std::string last = w::ShortDate(lastPlayedText(rec.lastPlayed, localDate()));
        if (rec.seconds == 0 && last.empty()) {
            Paragraph("Not played yet. Paradox counts the time this game runs while Paradox is open.", th::TextMuted(), th::F().smallText);
        } else {
            const char* tip = "The time this game has run while Paradox was open. It is Paradox's own count, so it can be less than the "
                              "total your store or the game shows. It stays on this PC.";
            const std::string total = rec.seconds == 0 ? std::string("Less than a minute") : playTimeText(rec.seconds);
            w::InfoRow("Played", total.c_str(), tip, false);
            if (!last.empty()) w::InfoRow("Last played", last.c_str(), tip, true);
        }
    }
    w::EndCard();
}

const LibraryGame* LibraryWindow::gameById(const std::string& id) const
{
    if (id.empty()) return nullptr;
    for (const LibraryGame& g : games_)
        if (g.entry.id == id) return &g;
    return nullptr;
}

std::vector<std::string> LibraryWindow::splashSteps() const
{
    // What startup actually did, in order: the catalog, the store scan, what was found.
    std::vector<std::string> steps;
    const size_t n = trainerCount(catalog_);
    steps.push_back(!catalogError_.empty() ? std::string("The catalog did not load")
                                           : "Catalog ready, " + std::to_string(n) + (n == 1 ? " trainer" : " trainers"));
    steps.push_back("Looked in Steam, Epic Games and GOG");
    size_t installed = 0;
    for (const LibraryGame& g : games_) installed += g.installed ? 1 : 0;
    std::string found = installed == 0 ? std::string("None of your games found yet")
                                       : std::to_string(installed) + (installed == 1 ? " of your games found" : " of your games found");
    for (const RunningGame& r : running_)
        if (r.hasTrainer) {
            found = r.name + " is running";
            break;
        }
    steps.push_back(found);
    return steps;
}

// ============================================================================ running games
void LibraryWindow::updateRunning()
{
    if (!watcher_) return;
    uint64_t rev = 0;
    const std::vector<ProcessEntry> list = watcher_->snapshot(&rev);
    if (rev == processRevision_) return;
    processRevision_ = rev;
    std::vector<RunningGame> now = matchRunning(games_, list);
    if (!runningKnown_) {
        // The first list (or the first after the library changed): nothing "started" just now.
        running_ = std::move(now);
        runningKnown_ = true;
        return;
    }
    const RunningChange change = diffRunning(running_, now);
    running_ = std::move(now);
    for (const RunningGame& r : change.stopped) {
        if (trainer_.hasFile() && trainerGameId_ == r.gameId && !findRunning(running_, r.gameId)) toast(r.name + " closed. Every cheat is off.");
    }
    for (const RunningGame& r : change.started) {
        if (const LibraryGame* pg = gameById(r.gameId); pg && pg->hasPlugin()) {
            // An in-game trainer: say where to load it, unless a load is already waiting for this game.
            if (!(plugin_.busy() && plugin_.gameId() == r.gameId)) toast(r.name + " started. Load its trainer from its page in the Library.");
            continue;
        }
        if (!r.hasTrainer) continue;
        if (trainer_.hasFile() && trainerGameId_ == r.gameId) {
            toast(r.name + " started. The trainer is attaching.");
            continue;
        }
        // Never take the screen from a trainer that is in use, or from Settings or Help.
        const bool busy = trainer_.hasFile() && trainer_.engineStatus().state == EngineState::Attached;
        if (settings_.autoOpenTrainer && !busy && (page_ == Page::Library || page_ == Page::Game)) {
            openGame(r.gameId);
            toast(r.name + " started. Its trainer is open and attaching.");
        } else {
            toast(r.name + " started. Its trainer is in the Library.");
        }
    }
}

void LibraryWindow::drawRunningBand(float cw)
{
    if (running_.empty()) return;
    const bool dev = opt_.devArg || settings_.dev;
    const LibraryGame* featured = search_[0] == 0 ? featuredGame(dev) : nullptr;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float rowH = w::Px(64);
    ImFont* nf = th::F().bodyBold;
    ImFont* sf = th::F().smallText;
    size_t shown = 0;
    for (const RunningGame& r : running_) {
        const LibraryGame* g = gameById(r.gameId);
        if (!g || g == featured) continue;   // the banner above shows it
        if (++shown > 3) break;
        const ImVec2 a = ImGui::GetCursorScreenPos(), b(a.x + cw, a.y + rowH);
        w::RaisedShadow(dl, a, b, w::RadiusCard(), 0.8f);
        w::GlassPanel(dl, a, b, w::RadiusCard(), 0.70f);
        const float thumbW = w::Px(36), thumbH = w::Px(48);
        const ImVec2 ca(a.x + w::Px(12), std::round(a.y + (rowH - thumbH) * 0.5f));
        drawCover(dl, *g, ca, ImVec2(ca.x + thumbW, ca.y + thumbH), w::RadiusSm(), 0);

        const bool mine = trainer_.hasFile() && trainerGameId_ == r.gameId;
        const bool attached = mine && trainer_.engineStatus().state == EngineState::Attached;
        std::string sub;
        const char* label = "Details";
        w::ButtonKind kind = w::ButtonKind::Ghost;
        bool loadPlugin = false;
        if (attached) {
            sub = "Running now. Its trainer is attached.";
            label = "Show trainer";
            kind = w::ButtonKind::Secondary;
        } else if (mine) {
            sub = "Running now. The trainer is attaching.";
            label = "Show trainer";
            kind = w::ButtonKind::Secondary;
        } else if (g->isPlugin()) {
            const PluginView pv = pluginView(*g);
            if (pv.state == PluginView::State::Loaded) sub = "Running now. Its trainer is loaded: press " + MenuKey(*g) + " in the game.";
            else if (pv.state == PluginView::State::Busy) sub = pv.line;
            else {
                sub = "Running now, without its trainer.";
                label = "Load trainer";
                kind = w::ButtonKind::Primary;
                loadPlugin = pv.state != PluginView::State::Missing;
            }
        } else if (r.hasTrainer) {
            sub = "Running now. Open the trainer to use its " + std::to_string(g->entry.cheats) + (g->entry.cheats == 1 ? " cheat." : " cheats.");
            label = "Open trainer";
            kind = w::ButtonKind::Primary;
        } else if (g->entry.status == TrainerStatus::Legacy) {
            sub = "Running now. Its trainer starts from its own launcher.";
        } else {
            sub = "Running now. Paradox has no trainer for it yet.";
        }
        const float bw = w::ButtonW(label);
        const float tx = ca.x + thumbW + w::Px(16);
        const float textW = b.x - w::Px(16) - bw - w::Px(16) - tx;
        const float ty = std::round(a.y + (rowH - w::Px(20 + 2 + 18)) * 0.5f);
        w::DrawTextFit(dl, nf, ImVec2(tx, ty + std::floor((w::Px(20) - w::FontPx(nf)) * 0.5f)), th::Text(), r.name.c_str(), textW);
        w::DrawIcon(dl, w::Icon::Pulse, ImVec2(std::round(tx + w::Px(7)), std::round(ty + w::Px(22 + 9))), w::Col(th::Good()), w::Px(14));
        w::DrawTextFit(dl, sf, ImVec2(tx + w::Px(20), ty + w::Px(22) + std::floor((w::Px(18) - w::FontPx(sf)) * 0.5f)), th::TextMuted(), sub.c_str(),
                       textW - w::Px(20));

        ImGui::SetCursorScreenPos(ImVec2(b.x - w::Px(16) - bw, std::round(a.y + (rowH - w::ControlH()) * 0.5f)));
        ImGui::PushID(r.gameId.c_str());
        if (w::Button(label, kind)) {
            if (loadPlugin) startPlugin(*g);
            openGame(r.gameId);
        }
        ImGui::PopID();
        ImGui::SetCursorScreenPos(a);
        ImGui::Dummy(ImVec2(cw, rowH + w::Px(12)));
    }
    ImGui::Dummy(ImVec2(0, w::Px(12)));
}

// ============================================================================ quick start (game page)
void LibraryWindow::drawQuickStart(float width)
{
    const LibraryGame* g = current();
    if (!g || settings_.tipSeen(g->entry.id) || trainerGameId_ != g->entry.id) return;
    const std::vector<QuickStep> steps = quickStart(helpContext(g->entry.id));
    if (steps.empty()) return;
    if (w::BeginCard("##quickstart", ImVec2(width, 0))) {
        w::CardHeader("Quick start", "shown once for each game");
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImFont* bf = th::F().body;
        ImFont* ms = th::F().monoSmall;
        const float iw = ImGui::GetContentRegionAvail().x;
        for (size_t i = 0; i < steps.size(); ++i) {
            const QuickStep& st = steps[i];
            const ImVec2 p = ImGui::GetCursorScreenPos();
            // Step number on a small tinted square.
            const float ring = w::Px(20);
            const ImVec2 rc(p.x + ring * 0.5f, p.y + w::Px(12));
            dl->AddRectFilled(ImVec2(rc.x - ring * 0.5f, rc.y - ring * 0.5f), ImVec2(rc.x + ring * 0.5f, rc.y + ring * 0.5f), w::Col(w::Alpha(th::AccentFill(), 0.28f)),
                              w::RadiusSm());
            const std::string num = std::to_string(i + 1);
            dl->AddText(ms, w::FontPx(ms), ImVec2(std::round(rc.x - w::TextW(ms, num.c_str()) * 0.5f), std::round(rc.y - w::FontPx(ms) * 0.5f)),
                        w::Col(th::Accent()), num.c_str());
            float tx = p.x + ring + w::Px(12);
            if (!st.key.empty()) tx += w::KeycapAt(dl, ImVec2(tx, p.y), st.key.c_str()) + w::Px(12);
            const float tw = p.x + iw - tx;
            const float h = WrappedH(bf, st.text, tw);
            DrawWrapped(dl, bf, ImVec2(tx, p.y + std::floor((w::Px(24) - w::FontPx(bf)) * 0.5f)), th::Text(), st.text, tw);
            ImGui::Dummy(ImVec2(iw, std::max(w::Px(24), h + w::Px(2))));
            ImGui::Dummy(ImVec2(0, w::Px(8)));
        }
        ImGui::Dummy(ImVec2(0, w::Px(4)));
        if (w::Button("Got it")) {
            settings_.tipsSeen.push_back(g->entry.id);
            saveSettings();
        }
        ImGui::SameLine(0, w::GapSm());
        if (w::Button("More help", w::ButtonKind::Ghost)) openHelp(g->entry.id);
    }
    w::EndCard();
    ImGui::Dummy(ImVec2(0, w::Gap()));
}

// ============================================================================ help
HelpContext LibraryWindow::helpContext(const std::string& gameId) const
{
    HelpContext c;
    c.catalogLoaded = catalogError_.empty();
    c.libraryGames = static_cast<int>(games_.size());
    for (const LibraryGame& g : games_) c.installedGames += g.installed ? 1 : 0;
    for (const RunningGame& r : running_) c.runningGames.push_back(r.name);
    c.detectionProblems = detected_.problems;
    c.elevated = opt_.elevated;

    bool trainerIsThis = false;
    if (const LibraryGame* g = gameById(gameId)) {
        c.gameId = g->entry.id;
        c.gameName = g->entry.name;
        c.process = g->entry.process;
        c.inCatalog = g->inCatalog;
        c.installed = g->installed;
        c.hasTrainer = g->hasTrainer();
        c.inGame = g->isPlugin();
        c.menuKey = g->entry.pluginKey;
        c.trainerStatus = g->inCatalog ? trainerStatusName(g->entry.status) : "";
        c.multiplayer = g->entry.multiplayer;
        c.installSource = installSourceName(g->source);
        c.running = findRunning(running_, g->entry.id) != nullptr;
        trainerIsThis = trainer_.hasFile() && trainerGameId_ == g->entry.id;
    } else if (gameId.empty() && trainer_.hasFile() && trainerGameId_.empty() && trainer_.cheatFile()) {
        // A cheat file opened by hand: the help is about its game.
        const CheatFile& cf = *trainer_.cheatFile();
        c.gameName = cf.game.name.empty() ? cf.game.process : cf.game.name;
        c.process = cf.game.process;
        c.hasTrainer = true;
        c.multiplayer = multiplayerName(cf.trainer.multiplayer);
        trainerIsThis = true;
    }
    if (trainerIsThis) {
        const EngineStatus& st = trainer_.engineStatus();
        c.trainerOpen = true;
        c.engineState = engineStateName(st.state);
        c.engineMessage = st.message;
        c.antiCheat = st.antiCheat;
        for (const Problem& p : st.fileProblems) c.fileErrors += p.isError() ? 1 : 0;
        c.build = st.build == BuildCheck::Verified ? "verified" : st.build == BuildCheck::NotVerified ? "not verified" : "unknown";
        c.buildLabel = st.build == BuildCheck::Verified ? st.buildLabel : std::string();
        c.signaturesOk = st.signaturesOk;
        c.signaturesTotal = st.signaturesTotal;
        c.onlineBlocked = st.cheatsBlocked;
        if (st.state == EngineState::Attached || st.processFound) c.running = true;
        if (const CheatFile* cf = trainer_.cheatFile()) {
            if (c.multiplayer.empty()) c.multiplayer = multiplayerName(cf->trainer.multiplayer);
            for (size_t i = 0; i < cf->cheats.size(); ++i) {
                if (!cf->cheats[i].partOf.empty()) continue;
                HelpCheat h;
                h.id = cf->cheats[i].id;
                h.name = cf->cheats[i].name;
                h.control = controlName(cf->cheats[i].control);
                if (i < st.cheats.size()) {
                    const CheatState& cs = st.cheats[i];
                    h.hotkey = cs.hotkey;
                    h.hotkeyStatus = cs.hotkeyStatus;
                    h.available = cs.available;
                    h.reason = cs.reason;
                    h.on = cs.on;
                }
                c.cheats.push_back(std::move(h));
            }
        }
    }
    return c;
}

void LibraryWindow::openHelp(const std::string& gameId, const std::string& topic)
{
    std::string id = gameId;
    if (id.empty() || !gameById(id)) {
        id.clear();
        if (trainer_.hasFile() && !trainerGameId_.empty()) id = trainerGameId_;
        else
            for (const RunningGame& r : running_)
                if (r.hasTrainer) {
                    id = r.gameId;
                    break;
                }
    }
    if (id != helpGameId_) {
        helpGameId_ = id;
        // Answers were about another game: ask again.
        if (asked_ && ask_[0]) answers_ = paradox::app::ask(ask_, helpContext(helpGameId_));
    }
    page_ = Page::Help;
    if (!topic.empty()) runAction("topic:" + topic, helpGameId_);
}

void LibraryWindow::ask(const std::string& question)
{
    openHelp(helpGameId_);   // about the open trainer's game when none was picked
    std::snprintf(ask_, sizeof(ask_), "%s", question.c_str());
    answers_ = paradox::app::ask(question, helpContext(helpGameId_));
    asked_ = !question.empty();
    page_ = Page::Help;
}

void LibraryWindow::runAction(const std::string& action, const std::string& gameId)
{
    const LibraryGame* g = gameById(gameId);
    if (action == "play") {
        if (g) play(*g);
    } else if (action == "attach") {
        trainer_.attachNow();
    } else if (action == "open_trainer") {
        if (g) openGame(g->entry.id);
    } else if (action == "add_game") {
        addGameRequested_ = true;
    } else if (action == "settings") {
        page_ = Page::Settings;
    } else if (action == "updates") {
        page_ = Page::Updates;
    } else if (action == "library") {
        page_ = Page::Library;
    } else if (action.rfind("topic:", 0) == 0) {
        const Answer a = answerFor(action.substr(6), helpContext(helpGameId_));
        if (a.topic) {
            std::snprintf(ask_, sizeof(ask_), "%s", a.topic->title.c_str());
            answers_ = {a};
            asked_ = true;
            page_ = Page::Help;
        }
    }
}

void LibraryWindow::drawSettingToggle(const char* id, const char* title, const std::string& desc, bool on, bool disabled,
                                      const std::function<void()>& flip)
{
    const float iw = ImGui::GetContentRegionAvail().x;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float textW = iw - w::ToggleW() - w::Px(16);
    dl->AddText(th::F().body, w::FontPx(th::F().body), p, w::Col(th::Text()), title);
    DrawWrapped(dl, th::F().smallText, ImVec2(p.x, p.y + w::Px(22)), th::TextMuted(), desc, textW);
    const float rowH = std::max(w::ControlH(), w::Px(22) + WrappedH(th::F().smallText, desc, textW));
    ImGui::SetCursorScreenPos(ImVec2(p.x + iw - w::ToggleW(), p.y + std::round((rowH - w::ControlH()) * 0.5f)));
    ImGui::BeginDisabled(disabled);
    if (w::Toggle(id, on)) flip();
    ImGui::EndDisabled();
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + rowH));
    ImGui::Dummy(ImVec2(iw, 0));
}

void LibraryWindow::drawFindings(const std::vector<Finding>& findings, float iw)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* bf = th::F().bodyBold;
    ImFont* sf = th::F().smallText;
    for (size_t i = 0; i < findings.size(); ++i) {
        const Finding& f = findings[i];
        if (i > 0) {
            const ImVec2 lp = ImGui::GetCursorScreenPos();
            w::FadeLine(dl, lp.x, lp.x + iw, lp.y + w::Px(6) + 0.5f, w::Col(th::RowLine()));
            ImGui::Dummy(ImVec2(iw, w::Px(12)));
        }
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const ImVec4 dot = f.severity == Severity::Problem ? th::Bad()
                           : f.severity == Severity::Warn  ? th::Warn()
                           : f.severity == Severity::Ok    ? th::Good()
                                                           : th::Info();
        const float textX = p.x + w::Px(20);
        const bool hasButton = !f.action.empty() && !f.actionLabel.empty();
        const float bw = hasButton ? w::ButtonW(f.actionLabel.c_str()) : 0.0f;
        const float tw = iw - w::Px(20) - (hasButton ? bw + w::Px(12) : 0.0f);
        const float h1 = std::max(w::Px(20), WrappedH(bf, f.title, tw));
        const float h2 = f.detail.empty() ? 0.0f : w::Px(2) + WrappedH(sf, f.detail, tw);
        w::StatusDot(dl, ImVec2(p.x + w::Px(5), p.y + w::Px(10)), dot);
        DrawWrapped(dl, bf, ImVec2(textX, p.y + std::floor((w::Px(20) - w::FontPx(bf)) * 0.5f)), th::Text(), f.title, tw);
        if (!f.detail.empty()) DrawWrapped(dl, sf, ImVec2(textX, p.y + h1 + w::Px(2)), th::TextMuted(), f.detail, tw);
        const float rowH = std::max(h1 + h2, hasButton ? w::ControlH() : 0.0f);
        if (hasButton) {
            ImGui::SetCursorScreenPos(ImVec2(p.x + iw - bw, p.y + std::max(0.0f, std::round((std::min(rowH, w::Px(48)) - w::ControlH()) * 0.5f))));
            ImGui::PushID(static_cast<int>(i));
            if (w::Button(f.actionLabel.c_str())) runAction(f.action, helpGameId_);
            ImGui::PopID();
        }
        ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + rowH));
        ImGui::Dummy(ImVec2(iw, 0));
    }
}

void LibraryWindow::drawAnswer(const Answer& a, size_t index, float width)
{
    if (!a.topic) return;
    const HelpTopic& t = *a.topic;
    const std::string live = topicLive(t.id, helpContext(helpGameId_));
    ImGui::PushID(static_cast<int>(index));
    if (w::BeginCard("##answer", ImVec2(width, 0))) {
        w::CardHeader(t.title.c_str(), index == 0 && answers_.size() > 1 ? "best match" : nullptr);
        Paragraph(t.summary, th::TextMuted());
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float iw = ImGui::GetContentRegionAvail().x;
        if (!live.empty()) {
            // The live line: inset, with a baby-blue edge on the left.
            ImGui::Dummy(ImVec2(0, w::Px(12)));
            ImFont* bf = th::F().body;
            const float pad = w::Px(12);
            const float tw = iw - pad * 2 - w::Px(4);
            const float h = WrappedH(bf, live, tw) + pad * 2;
            const ImVec2 p = ImGui::GetCursorScreenPos();
            w::InsetField(dl, p, ImVec2(p.x + iw, p.y + h), w::Radius());
            dl->AddRectFilled(ImVec2(p.x, p.y), ImVec2(p.x + w::Px(3), p.y + h), w::Col(th::Accent()), w::Radius(), ImDrawFlags_RoundCornersLeft);
            DrawWrapped(dl, bf, ImVec2(p.x + pad + w::Px(4), p.y + pad), th::Text(), live, tw);
            ImGui::Dummy(ImVec2(iw, h));
        }
        ImGui::Dummy(ImVec2(0, w::Px(12)));
        ImFont* bf = th::F().body;
        ImFont* ms = th::F().monoSmall;
        for (size_t i = 0; i < t.steps.size(); ++i) {
            const ImVec2 p = ImGui::GetCursorScreenPos();
            // Step number on a small tinted square, as in the quick start guide.
            const float ring = w::Px(20);
            const ImVec2 rc(p.x + ring * 0.5f, p.y + w::Px(12));
            dl->AddRectFilled(ImVec2(rc.x - ring * 0.5f, rc.y - ring * 0.5f), ImVec2(rc.x + ring * 0.5f, rc.y + ring * 0.5f), w::Col(w::Alpha(th::AccentFill(), 0.28f)),
                              w::RadiusSm());
            const std::string num = std::to_string(i + 1);
            dl->AddText(ms, w::FontPx(ms), ImVec2(std::round(rc.x - w::TextW(ms, num.c_str()) * 0.5f), std::round(rc.y - w::FontPx(ms) * 0.5f)),
                        w::Col(th::Accent()), num.c_str());
            const float tx = ring + w::Px(12);
            const float h = WrappedH(bf, t.steps[i], iw - tx);
            DrawWrapped(dl, bf, ImVec2(p.x + tx, p.y + std::floor((w::Px(24) - w::FontPx(bf)) * 0.5f)), th::Text(), t.steps[i], iw - tx);
            ImGui::Dummy(ImVec2(iw, std::max(w::Px(24), h + w::Px(4)) + w::Px(8)));
        }
        if (!t.related.empty()) {
            ImGui::Dummy(ImVec2(0, w::Px(8)));
            const ImVec2 p = ImGui::GetCursorScreenPos();
            ImFont* sf = th::F().smallText;
            const float chipH = w::Px(28);
            dl->AddText(sf, w::FontPx(sf), ImVec2(p.x, std::floor(p.y + (chipH - w::FontPx(sf)) * 0.5f)), w::Col(th::TextMuted()), "Related");
            float x = p.x + w::TextW(sf, "Related") + w::Px(12);
            float y = p.y;
            for (const std::string& rid : t.related) {
                const HelpTopic* rt = findTopic(rid);
                if (!rt) continue;
                const float bw = w::ChipW(rt->title.c_str());
                if (x + bw > p.x + iw && x > p.x + w::Px(80)) {
                    x = p.x;
                    y += chipH + w::Px(8);
                }
                ImGui::SetCursorScreenPos(ImVec2(x, y));
                ImGui::PushID(rid.c_str());
                if (w::Chip(rt->title.c_str())) runAction("topic:" + rid, helpGameId_);
                ImGui::PopID();
                x += bw + w::Px(8);
            }
            ImGui::SetCursorScreenPos(ImVec2(p.x, y + chipH));
            ImGui::Dummy(ImVec2(iw, 0));
        }
    }
    w::EndCard();
    ImGui::PopID();
    ImGui::Dummy(ImVec2(0, w::Gap()));
}

void LibraryWindow::drawHelp(float mw, float mh)
{
    const float padX = mw >= w::Px(900) ? w::Px(32) : w::Px(24);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padX, w::Px(24)));
    ImGui::BeginChild("##help", ImVec2(mw, mh), ImGuiChildFlags_AlwaysUseWindowPadding, 0);
    ImGui::PopStyleVar();
    const float cw = ImGui::GetContentRegionAvail().x;
    const LibraryGame* hg = gameById(helpGameId_);
    const HelpContext ctx = helpContext(helpGameId_);
    drawPageTitle("Help", hg ? "Using the " + hg->entry.name + " trainer, and a check of your setup"
                             : std::string("Using Paradox and its trainers, and a check of your setup"));
    ImGui::Dummy(ImVec2(0, w::Px(24)));

    const bool wide = cw >= w::Px(860);
    const float sideW = wide ? std::min(w::Px(340), std::floor(cw * 0.36f)) : cw;
    const float mainW = wide ? cw - sideW - w::Px(24) : cw;
    const ImVec2 top = ImGui::GetCursorScreenPos();

    // ---------------------------------------------------------------- main column
    ImGui::BeginGroup();
    {
        // About: which game the answers and the setup check are about.
        ImFont* sf = th::F().smallText;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 ap = ImGui::GetCursorScreenPos();
        dl->AddText(sf, w::FontPx(sf), ImVec2(ap.x, std::floor(ap.y + (w::ControlH() - w::FontPx(sf)) * 0.5f)), w::Col(th::TextMuted()), "Help for");
        ImGui::SetCursorScreenPos(ImVec2(ap.x + w::TextW(sf, "Help for") + w::Px(12), ap.y));
        ImGui::SetNextItemWidth(std::min(w::Px(280), mainW - w::Px(80)));
        const std::string preview = hg ? hg->entry.name : std::string("Paradox in general");
        if (w::BeginCombo("##about", preview.c_str())) {
            if (w::ComboItem("Paradox in general", !hg)) {
                helpGameId_.clear();
                if (asked_ && ask_[0]) answers_ = paradox::app::ask(ask_, helpContext(helpGameId_));
            }
            for (const LibraryGame& g : games_) {
                if (!g.installed && !g.hasTrainer() && !findRunning(running_, g.entry.id)) continue;
                ImGui::PushID(g.entry.id.c_str());
                if (w::ComboItem(g.entry.name.c_str(), hg == &g)) {
                    helpGameId_ = g.entry.id;
                    if (asked_ && ask_[0]) answers_ = paradox::app::ask(ask_, helpContext(helpGameId_));
                }
                ImGui::PopID();
            }
            w::EndCombo();
        }
        ImGui::SetCursorScreenPos(ImVec2(ap.x, ap.y + w::ControlH() + w::Px(16)));

        // The question box.
        const ImVec2 qp = ImGui::GetCursorScreenPos();
        const float askW = w::ButtonIconW("Ask");
        ImGui::SetNextItemWidth(mainW - askW - w::GapSm());
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(w::Px(12 + 16 + 8), ImGui::GetStyle().FramePadding.y));
        const bool enter = ImGui::InputTextWithHint("##ask", "Ask a question, like: why is a cheat greyed out", ask_, sizeof(ask_),
                                                    ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::PopStyleVar();
        w::InsetItem();
        w::DrawIcon(dl, w::Icon::Help, ImVec2(qp.x + w::Px(12 + 8), std::round(qp.y + w::ControlH() * 0.5f)), w::Col(th::TextMuted()), w::Px(16));
        ImGui::SetCursorScreenPos(ImVec2(qp.x + mainW - askW, qp.y));
        const bool askClicked = w::ButtonIcon("##askbtn", w::Icon::Send, "Ask", w::ButtonKind::Primary, ImVec2(askW, 0));
        if (enter || askClicked) {
            answers_ = paradox::app::ask(ask_, ctx);
            asked_ = ask_[0] != 0;
        }
        ImGui::SetCursorScreenPos(ImVec2(qp.x, qp.y + w::ControlH() + w::Px(12)));

        // Suggested questions, as chips that wrap.
        {
            const std::vector<std::string> sugg = suggestedQuestions(ctx);
            const ImVec2 cp = ImGui::GetCursorScreenPos();
            float x = cp.x, y = cp.y;
            const float chipH = w::Px(28);
            for (size_t i = 0; i < sugg.size(); ++i) {
                const float bw = w::ChipW(sugg[i].c_str());
                if (x + bw > cp.x + mainW && x > cp.x) {
                    x = cp.x;
                    y += chipH + w::Px(8);
                }
                ImGui::SetCursorScreenPos(ImVec2(x, y));
                ImGui::PushID(static_cast<int>(i));
                if (w::Chip(sugg[i].c_str())) {
                    std::snprintf(ask_, sizeof(ask_), "%s", sugg[i].c_str());
                    answers_ = paradox::app::ask(ask_, ctx);
                    asked_ = true;
                }
                ImGui::PopID();
                x += bw + w::Px(8);
            }
            ImGui::SetCursorScreenPos(ImVec2(cp.x, y + chipH + w::Px(24)));
            ImGui::Dummy(ImVec2(mainW, 0));
        }

        if (asked_ && !answers_.empty()) {
            for (size_t i = 0; i < answers_.size(); ++i) drawAnswer(answers_[i], i, mainW);
            if (w::Button("Show all topics")) {
                asked_ = false;
                ask_[0] = '\0';
                answers_.clear();
            }
        } else {
            if (asked_) {
                if (w::BeginCard("##noanswer", ImVec2(mainW, 0))) {
                    w::CardHeader("No answer for that yet", nullptr);
                    Paragraph("The helper knows about starting a trainer, hotkeys, greyed-out cheats, game updates, multiplayer, anti-cheat and "
                              "safety. Try other words, or pick a topic below.",
                              th::TextMuted());
                }
                w::EndCard();
                ImGui::Dummy(ImVec2(0, w::Gap()));
            }
            // Every topic, to browse.
            if (w::BeginCard("##topics", ImVec2(mainW, 0))) {
                w::CardHeader("Topics", (std::to_string(helpTopics().size()) + " answers").c_str());
                const float iw = ImGui::GetContentRegionAvail().x;
                ImDrawList* cdl = ImGui::GetWindowDrawList();
                ImFont* nf = th::F().bodyBold;
                const float rowH = w::Px(52);
                for (size_t i = 0; i < helpTopics().size(); ++i) {
                    const HelpTopic& t = helpTopics()[i];
                    const ImVec2 p = ImGui::GetCursorScreenPos();
                    ImGui::PushID(t.id.c_str());
                    const bool clicked = ImGui::InvisibleButton("##topic", ImVec2(iw, rowH));
                    ImGui::PopID();
                    const bool hov = ImGui::IsItemHovered();
                    if (hov) {
                        cdl->AddRectFilled(ImVec2(p.x - w::Px(8), p.y), ImVec2(p.x + iw + w::Px(8), p.y + rowH), w::Col(w::Alpha(th::Surface2(), 0.9f)),
                                           w::Radius());
                        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    } else if (i > 0) {
                        w::FadeLine(cdl, p.x, p.x + iw, p.y + 0.5f, w::Col(th::RowLine()));
                    }
                    const float ty = p.y + std::round((rowH - w::Px(20 + 18)) * 0.5f);
                    w::DrawTextFit(cdl, nf, ImVec2(p.x, ty + std::floor((w::Px(20) - w::FontPx(nf)) * 0.5f)), th::Text(), t.title.c_str(), iw - w::Px(32));
                    w::DrawTextFit(cdl, sf, ImVec2(p.x, ty + w::Px(20) + std::floor((w::Px(18) - w::FontPx(sf)) * 0.5f)), th::TextMuted(),
                                   t.summary.c_str(), iw - w::Px(32));
                    w::DrawIcon(cdl, w::Icon::ChevronRight, ImVec2(p.x + iw - w::Px(8), std::round(p.y + rowH * 0.5f)),
                                w::Col(hov ? th::Text() : th::TextMuted()), w::Px(16));
                    if (clicked) runAction("topic:" + t.id, helpGameId_);
                }
            }
            w::EndCard();
        }
        ImGui::Dummy(ImVec2(mainW, 0));
    }
    ImGui::EndGroup();
    const float mainBottom = ImGui::GetItemRectMax().y;

    // ---------------------------------------------------------------- setup check
    if (wide) ImGui::SetCursorScreenPos(ImVec2(top.x + mainW + w::Px(24), top.y));
    else ImGui::Dummy(ImVec2(0, w::Gap()));
    ImGui::BeginGroup();
    if (w::BeginCard("##setupcheck", ImVec2(sideW, 0))) {
        w::CardHeader("Setup check", hg ? hg->entry.name.c_str() : "Paradox");
        const float iw = ImGui::GetContentRegionAvail().x;
        drawFindings(diagnose(ctx), iw);
        ImGui::Dummy(ImVec2(0, w::Px(16)));
        if (w::Button("Check again")) {
            if (watcher_) watcher_->pollNow();
            updateRunning();
            trainer_.pollNow();
            toast("Checked again.", 3.0);
        }
        ImGui::Dummy(ImVec2(0, w::Px(12)));
        Paragraph("The helper and the check run on this PC. Nothing is sent anywhere.", th::TextMuted(), th::F().smallText);
    }
    w::EndCard();
    ImGui::EndGroup();
    const float sideBottom = ImGui::GetItemRectMax().y;
    if (wide) {
        ImGui::SetCursorScreenPos(ImVec2(top.x, std::max(mainBottom, sideBottom) + w::Px(8)));
        ImGui::Dummy(ImVec2(cw, 0));
    }
    w::EndScrollChild();
}

}  // namespace paradox::app
