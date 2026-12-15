// Paradox app: the game library (milestone M4). Started without a cheat file, Paradox shows this
// shell: title bar, sidebar (Library, Updates, Settings) and the pages. A game page reuses the
// one TrainerWindow (header with cover and Play, the cheat menu); "legacy" catalog entries (a
// trainer that still ships with its own launcher) and games without a trainer get an info page.
//
// Platform work (textures, starting games, file dialogs) goes through LibraryPlatform, so the
// render harness can run it offscreen and never starts anything.
#pragma once
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/catalog.h"
#include "core/helper.h"
#include "core/library.h"
#include "core/covers.h"
#include "core/playtime.h"
#include "core/plugin.h"
#include "core/running.h"
#include "core/update.h"
#include "imgui.h"
#include "trainer_window.h"

namespace paradox::app {

struct Texture {
    ImTextureID id = 0;
    int width = 0, height = 0;
};

struct LibraryPlatform {
    // Loads an image file as a texture; 'blurred' asks for a tiny downscaled copy (for the glass
    // backdrop). nullopt when it cannot be loaded. Textures live until the platform goes away.
    std::function<std::optional<Texture>(const std::filesystem::path&, bool blurred)> loadTexture;
    // Starts a game or opens a folder; returns "" or an error message.
    std::function<std::string(const LaunchTarget&)> launch;
    std::function<std::string(const std::filesystem::path& folder)> openFolder;
    // Opens one of Paradox's own web pages (the supported games list) in the browser.
    std::function<std::string(const std::string& url)> openUrl;
    // Adds or removes Paradox in Windows' startup list (HKCU Run); returns "" or an error.
    std::function<std::string(bool on)> setStartWithWindows;
    // In-game trainers: the operations that load one (given how to start the game), and whether
    // one is loaded in a process. Unset in the render harness, which never opens a process.
    std::function<PluginOps(std::function<std::string()> startGame)> pluginOps;
    std::function<bool(uint32_t pid, const std::filesystem::path& dll)> pluginLoaded;
    // Fetches a file over https (game covers only). Unset in the render harness, which stays offline.
    CoverFetcher::Download download;
    // Updates of the app: the https GET for the release list and the installer, and handing over
    // to a downloaded installer ("" or why it could not be started; Paradox then closes). Unset in
    // the render harness.
    UpdateOps updateOps;
    std::function<std::string(const std::filesystem::path& installer)> applyUpdate;
};

struct LibraryOptions {
    std::filesystem::path settingsRoot;
    std::filesystem::path catalogFile;     // "" = defaultCatalogPath()
    DetectSources sources;
    bool devArg = false;                   // --dev
    bool harness = false;                  // render harness: launching only reports
    std::string pluginState;               // render harness: draw an in-game trainer as waiting, loaded or failed
    std::string updateState;               // render harness: the Updates page's state
    // Updates: whether this copy was put here by the installer (only then can it replace
    // itself), and whether to leave the update check out of this run.
    bool installed = false;
    bool noUpdate = false;
    bool updated = false;        // just updated: say so once
    // Running games: the process list provider and how often to ask it (0 = once). The window
    // passes listProcesses every 2 s; the harness a fixed list (--processes), never the machine's.
    ProcessWatcher::Provider processes;
    unsigned processPollMs = 2000;
    bool elevated = false;                 // Paradox runs as administrator (for the setup check)
};

inline constexpr const char* kSupportedGamesUrl = "https://thefarawaydev.github.io/paradox-trainers/#games";

class LibraryWindow {
public:
    LibraryWindow(LibraryOptions opt, TrainerWindow& trainer, LibraryPlatform platform);
    ~LibraryWindow();                      // writes play time that was counted but not saved yet

    void reload();                         // catalog, settings, detection
    void draw();                           // full viewport
    std::string windowTitle() const;

    // Pages.
    bool openGame(const std::string& id);  // false when the id is not in the library
    void openCheatFile(const std::filesystem::path& file);   // dropped or picked trainer.json
    void showPage(const std::string& page);   // "library", "updates", "help", "settings", "credits"
    void setSearch(const std::string& text);
    // Help page: ask a question (harness --ask), or open it about a game ("" = the open trainer's).
    void ask(const std::string& question);
    void openHelp(const std::string& gameId, const std::string& topic = {});

    // Startup animation: whether the user wants it, and the line it shows under the trace.
    bool startupAnimation() const { return settings_.startupAnimation; }
    bool backgroundAnimation() const { return settings_.backgroundAnimation; }
    bool fitToWindow() const { return settings_.fitToWindow; }
    std::vector<std::string> splashSteps() const;   // the startup animation's checklist
    // The startup animation draws the brand itself until it has landed in the sidebar.
    void hideBrand(bool on) { hideBrand_ = on; }
    const AppSettings& appSettings() const { return settings_; }
    // Work that must go on while the window is hidden in the notification area: running games
    // (auto-open), play time and the trainer's status (Remember cheats).
    void tick();
    // The last message shown (toast) and a number that changes with each one, so main.cpp can
    // repeat it as a notification while the window is hidden.
    uint64_t noticeSerial() const { return noticeSerial_; }
    const std::string& notice() const { return toast_; }

    // "Add game": main.cpp shows the exe picker after the frame and calls addGame.
    bool takeAddGameRequest();
    // Set once Paradox has handed over to an update's installer: main.cpp closes the window.
    bool takeQuitRequest();
    void addGame(const std::filesystem::path& exe);

    // Render harness.
    bool settled() const;
    void harnessFavourite(const std::string& gameId) { setFavourite(gameId, !settings_.favourite(gameId)); }   // as a click on its star
    const std::vector<LibraryGame>& games() const { return games_; }

private:
    enum class Page : uint8_t { Library, Updates, Help, Settings, Credits, Game };

    void drawSidebar(const ui::w::Shell& sh);
    void drawPageHead(const ui::w::Shell& sh, float h);
    void drawLibrary(float w, float h);
    void drawCard(const LibraryGame& g, size_t index, ImVec2 pos, float w, float coverH, float metaH);
    void drawGamePage(float w, float h);
    void drawInfoPage(const LibraryGame& g, float width);
    void drawUpdates(float w, float h);
    void drawUpdateCard(float width);
    void checkForUpdates(bool download);
    void installUpdate();
    void pollUpdate();
    void drawSettings(float w, float h);
    void drawCredits(float w, float h);
    void drawHelp(float w, float h);
    void drawAnswer(const Answer& a, size_t index, float width);
    void drawFindings(const std::vector<Finding>& findings, float width);
    void drawRunningBand(float width);
    void drawNoGames(float width);
    // The banner at the top of the library: the running game with a trainer, else the first of the
    // user's games with one. Null when there is none.
    const LibraryGame* featuredGame(bool dev) const;
    void drawFeatured(const LibraryGame& g, float width);
    void drawQuickStart(float width);
    void drawSettingToggle(const char* id, const char* title, const std::string& desc, bool on, bool disabled, const std::function<void()>& flip);
    void drawPageTitle(const char* title, const std::string& sub);

    void drawCover(ImDrawList* dl, const LibraryGame& g, ImVec2 a, ImVec2 b, float rounding, ImDrawFlags corners, float reflect = 0.0f);
    void drawBackdrop(ImDrawList* dl, const LibraryGame& g, ImVec2 a, ImVec2 b);
    const Texture* texture(const std::filesystem::path& p, bool blurred);
    void play(const LibraryGame& g);
    // In-game trainers (core/plugin.h): what to show for one, starting a load, and its card.
    struct PluginView {
        enum class State : uint8_t { Missing, Idle, Busy, Loaded, Failed } state = State::Idle;
        PluginStep step = PluginStep::Idle;
        std::string line, hint;
        bool running = false;
    };
    PluginView pluginView(const LibraryGame& g);
    void startPlugin(const LibraryGame& g);
    void pollPlugin();
    void drawPluginCard(const LibraryGame& g, const PluginView& v);
    void setDev(bool on);
    void rebuild();                        // library list from catalog + detection
    const LibraryGame* current() const;
    void syncChrome();
    void updateRunning();
    HelpContext helpContext(const std::string& gameId) const;
    const LibraryGame* gameById(const std::string& id) const;
    void runAction(const std::string& action, const std::string& gameId);
    void saveSettings();
    void toast(const std::string& text, double seconds = 6.0);
    // Favourite games: the star on a library card and on the game page. A click is noted and
    // applied at the start of the next frame, since it reorders the library.
    void setFavourite(const std::string& gameId, bool on);
    std::string favouriteFlip_;
    // Play time (core/playtime.h): counted about once a second while a library game runs.
    void trackPlayTime();
    void drawPlayTimeCard(const LibraryGame& g, float width);
    PlayTimes playTimes_;
    std::chrono::steady_clock::time_point lastPlayStep_{};

    LibraryOptions opt_;
    TrainerWindow& trainer_;
    LibraryPlatform platform_;
    Catalog catalog_;
    std::string catalogError_;
    AppSettings settings_;
    std::string settingsError_;
    Detected detected_;
    std::vector<LibraryGame> games_;
    Page page_ = Page::Library;
    Page shownPage_ = Page::Library;   // for the short fade when the page changes
    double pageShownAt_ = -1.0;
    std::string gameId_;                   // the game page's game
    std::string trainerGameId_;            // whose cheat file the trainer has open ("" = ad hoc file)
    char search_[128] = {};
    bool addGameRequested_ = false;
    std::string toast_;
    double toastUntil_ = 0;
    std::string toastDrawn_;               // the toast on screen, to time its fade in
    double toastDrawnUntil_ = 0, toastShownAt_ = 0;
    std::vector<float> cardHover_;         // 0..1 per library card (and the add tile), eased on hover
    bool focusSearch_ = false;             // Ctrl+F: focus the library search on the next frame
    float settingsScrollTo_ = -1.0f;       // settings page: where the section list is scrolling to
    void handleShortcuts();
    void drawAddTile(ImVec2 pos, float w, float h, size_t slot);
    std::string noticeSeen_;
    double noticeSeenUntil_ = 0;
    uint64_t noticeSerial_ = 0;
    void bumpNotice();
    std::map<std::pair<std::wstring, bool>, std::optional<Texture>> textures_;
    std::optional<std::string> imguiLicense_;   // <exe dir>\licenses\imgui.txt, read on first view
    // Running games.
    std::unique_ptr<ProcessWatcher> watcher_;
    uint64_t processRevision_ = 0;
    bool runningKnown_ = false;            // the first list was matched (no "started" toasts for it)
    std::vector<RunningGame> running_;
    float pageRight_ = 0.0f;   // screen x of the game page's content right edge
    bool hideBrand_ = false;
    // Updates of the app.
    Updater updater_;
    AppVersion version_;                   // this copy's
    AppVersion failedUpdate_;              // a version whose install was tried at startup and did not take
    bool updateToldReady_ = false;
    std::chrono::steady_clock::time_point lastUpdateCheck_{};
    bool quitRequested_ = false;
    std::string updateError_;              // the installer could not be started
    // In-game trainers.
    PluginLoader plugin_;
    CoverFetcher covers_;
    void resolveCovers();   // covers Paradox fetched earlier; asks for the missing ones
    void pollCovers();
    PluginStep pluginStepSeen_ = PluginStep::Idle;   // for the message when a load ends
    std::string pluginSeenGame_;           // the last "is it loaded" answer: game, process, when
    uint32_t pluginSeenPid_ = 0;
    bool pluginSeenLoaded_ = false;
    double pluginSeenAt_ = -1e9;
    // Help page.
    std::string helpGameId_;               // the game the help is about ("" = Paradox in general)
    char ask_[256] = {};
    bool asked_ = false;
    std::vector<Answer> answers_;
};

}  // namespace paradox::app
