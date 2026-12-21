// Paradox app: the trainer window (milestone M3). Owns the Engine of the open cheat file and draws
// the whole client area with Dear ImGui: title strip, game header with the status pills, one card
// per category with a form row per cheat (label / control / live value / hotkey chip), the side
// cards and the footer. Platform code (window, D3D11, file dialog, keyboard hook) lives in main.cpp.
#pragma once
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/model.h"
#include "core/settings.h"
#include "core/sounds.h"
#include "imgui.h"
#include "paradox/engine.h"

namespace paradox::ui::w {
struct Shell;
}

namespace paradox::app {

// Smallest client area (logical px) the layout is designed for; main.cpp enforces it.
inline constexpr int kMinWidth = 800;
inline constexpr int kMinHeight = 560;
inline constexpr int kDefaultWidth = 1280;
inline constexpr int kDefaultHeight = 800;

struct WindowOptions {
    std::filesystem::path settingsRoot;   // per-game ini files go to <root>\games
    bool hotkeys = true;                  // register global hotkeys
    uint32_t pid = 0;                     // attach to exactly this process (0: by exe name)
    // Plays a hotkey tone (core/sounds.h). Only the real window sets it: the render harness and
    // the tests leave it empty, so they never make a sound.
    std::function<void(Tone)> playTone;
};

// How the library's game page decorates the trainer header: a cover left of the title, buttons
// (Play) right of Attach / Detach, and an optional backdrop behind the header (the glass look).
struct HeroChrome {
    struct Action {
        std::string id, label, tip;
        bool primary = false;
        bool enabled = true;
        bool playIcon = false;
        bool active = false;   // an icon action that is a mark the user set (the favourite star)
    };
    std::function<void(ImDrawList*, ImVec2, ImVec2)> drawCover;      // empty: no cover
    // Behind the whole game page (fixed while it scrolls): the game's art the glass panels sit on.
    std::function<void(ImDrawList*, ImVec2, ImVec2)> drawBackdrop;   // empty: none
    std::vector<Action> actions;
    std::string waitingHint;   // banner text while waiting for the game ("" = the default text)
    // Tooltips in plain words, without value names, types or signature errors. The library sets
    // it unless developer mode is on; a cheat file opened on its own keeps the detail.
    bool plain = false;
    // Drawn below the status banner, above the cheat menu (the quick-start guide). Gets the width.
    std::function<void(float)> drawAfterBanner;
    // A card of the library's in the side column, under "About this trainer" (play time). Gets the width.
    std::function<void(float)> drawSideCard;
};

class TrainerWindow {
public:
    explicit TrainerWindow(WindowOptions opt);
    ~TrainerWindow();
    TrainerWindow(const TrainerWindow&) = delete;
    TrainerWindow& operator=(const TrainerWindow&) = delete;

    // Stops the current engine (restoring its patches) and starts one for this cheat file. A file
    // with errors still opens (the window lists the problems). False when nothing could be loaded.
    bool open(const std::filesystem::path& cheatFile);
    void close();                          // stops the engine: unfreezes, restores patches
    bool hasFile() const { return engine_ != nullptr; }

    void draw();                           // one ImGui frame's worth of UI, full viewport

    // Inside the library: the game page body (header, banner, cheat menu) in a scrolling child of
    // this size at the cursor, plus the popups. The library draws the title bar and sidebar.
    void setChrome(HeroChrome chrome) { chrome_ = std::move(chrome); }
    void drawEmbedded(float width, float height);
    // What a status line says about this trainer: a dot, the game, what Paradox is doing with it,
    // and the longer text for a tooltip.
    struct StatusLine {
        ImVec4 dot;
        std::string name, detail, tip;
    };
    StatusLine statusLine() const;
    // Screen x of the embedded page's content right edge, from the last drawEmbedded (0 before it).
    float contentRight() const { return contentRight_; }
    std::string takeHeroAction();          // id of a chrome action clicked ("" = none)
    const EngineStatus& engineStatus() const { return status_; }
    const std::filesystem::path& file() const { return file_; }
    const CheatFile* cheatFile() const;    // the open file's contents (nullptr = none)
    void attachNow();                      // resume attaching after Detach (the helper's Attach button)

    // Hotkey sounds (core/sounds.h): a tone when a hotkey, not a click in this window, switches a
    // cheat. main.cpp calls soundTick() on every pass of its loop, also while the window is
    // minimized or hidden; it looks at the engine about 30 times a second and costs nothing when
    // the sounds are off. wantsSoundTick() is true while that loop should not sleep for long.
    void setHotkeySounds(bool on) { hotkeySounds_ = on; }
    void soundTick();
    bool wantsSoundTick() const;

    std::string windowTitle() const;       // "Paradox - <game>"
    bool takeOpenRequest();                // the user asked for the file dialog (consumes it)

    // Hotkey editor. While capturing, main.cpp feeds key presses (from its keyboard hook, so keys
    // other programs or the engine own still reach the editor) and Esc / Backspace / focus loss.
    bool capturing() const { return captureIndex_ >= 0; }
    void captureKeyEvent(uint32_t vk, bool ctrl, bool shift, bool alt);
    void cancelCapture();

    // Render harness helpers (--screenshot mode).
    bool settled() const;                  // attached, refused, bad file, detached or no file
    bool attached() const;
    void pollNow();
    std::string harnessToggle(const std::string& cheatId);
    std::string harnessPress(const std::string& cheatId);
    std::string harnessSet(const std::string& cheatId, const std::string& number);
    void harnessShowSignatures() { showSignaturesPopup_ = true; }
    void harnessShowPresets() { showPresetsPopup_ = true; }
    void harnessFold(const std::string& categoryId) { collapsed_.insert(categoryId); }
    // As a click on a cheat's pin; applied with the next frame. One cheat a frame, as with a mouse.
    void harnessPin(const std::string& cheatId) { pinFlip_ = cheatId; }
    void harnessCapture(const std::string& cheatId);

private:
    // The window just gave the engine a command itself: what it changed makes no sound.
    void muteSound();
    bool soundsActive() const;
    bool hotkeySounds_ = true;
    bool soundBaseValid_ = false;
    EngineStatus soundBase_;               // the status the next soundTick compares with
    std::chrono::steady_clock::time_point lastSoundTick_{};
    // Pinned cheats: the card at the top of the menu, rebuilt when the list changes.
    void syncPinned();
    CardModel pinnedCard_;
    std::string pinFlip_;                  // a cheat whose pin was clicked this frame (applied after the menu is drawn)
    float contentRight_ = 0.0f;
    struct RowUi {
        char input[64] = {};
        bool inputInit = false;
        double slider = 0;
        bool sliderInit = false;
        std::string error;
        double errorUntil = 0;             // ImGui time; 0 = while the condition lasts
    };
    enum class PendingKind : uint8_t { None, Toggle, Press, Select, Number };
    struct Pending {
        PendingKind kind = PendingKind::None;
        int row = -1;
        int option = 0;
        double number = 0;
        std::string text;
    };

    void poll(bool force);
    void drawBody(float width);
    void drawOverlays();
    void drawTitleBar(const ui::w::Shell& sh, float width);
    void drawEmpty(float width);
    void drawHero(float width);
    void drawBanner(float width);
    void drawProblems(float width);
    void drawMenu(float width);
    void drawCard(const CardModel& card, float width);
    void drawRow(const RowModel& row, float innerW, bool first);
    void drawHotkeyChip(const RowModel& row, const CheatState* cs, ImVec2 pos, float width, float height);
    void drawSideCards(float width);
    void drawFooter(float width, float height);
    void drawSignaturesPopup();
    void drawPresetsPopup();
    void drawWarningDialog();

    // Commands (with warnings and error reporting).
    void request(const RowModel& row, PendingKind kind, int option = 0, double number = 0, const std::string& text = {});
    void execute(const Pending& p);
    void applyNumberText(const RowModel& row, const std::string& text);
    void applyHotkey(int rowIndex, const std::string& text);
    void setRowError(size_t cheatIndex, const std::string& msg, double seconds = 5.0);
    void beginCapture(int cheatIndex);
    void loadSettings();
    void saveSettings();
    // Remember cheats: on attach the remembered switches come back on; while attached the list
    // follows the switches (also those turned with hotkeys).
    void setRememberCheats(bool on);
    void syncRemember();
    void armRemembered();
    static bool isOn(const CheatState& c);   // on in the game, or set up to be
    // Presets: named sets of switches, kept with the game's settings.
    std::vector<std::string> switchesOn() const;
    void applyPreset(const CheatPreset& preset);

    const CheatState* cheatState(size_t cheatIndex) const;
    const ValueState* valueState(const std::string& name) const;
    const RowModel* rowByIndex(int cheatIndex) const;
    std::string liveText(const RowModel& row, const CheatState* cs, bool* ok) const;

    WindowOptions opt_;
    std::unique_ptr<Engine> engine_;
    std::filesystem::path file_;
    MenuModel menu_;
    EngineStatus status_;
    std::vector<ValueState> values_;
    std::unordered_map<std::string, size_t> valueIndex_;
    std::vector<RowUi> rows_;
    GameSettings settings_;
    std::filesystem::path settingsFile_;
    std::string settingsError_;
    double lastStatus_ = -1, lastValues_ = -1, now_ = 0;
    bool openRequested_ = false;
    int captureIndex_ = -1;
    std::string captureMessage_;
    bool captureArmed_ = false;            // the click that started the capture has been released
    bool showSignaturesPopup_ = false;
    bool showPresetsPopup_ = false;
    char presetName_[64] = {};
    Pending pending_;
    bool openWarning_ = false;
    HeroChrome chrome_;
    std::string heroAction_;
    std::set<std::string> collapsed_;      // category cards folded by the user
    bool wasAttached_ = false;
    int armedPeak_ = 0;            // cheats set up beforehand that the engine is turning on
    std::string restoreNote_;
    double restoreNoteUntil_ = 0;
};

}  // namespace paradox::app
