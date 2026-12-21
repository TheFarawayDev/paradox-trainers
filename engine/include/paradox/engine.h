// Paradox engine: the public API a trainer UI is built on.
//
// ============================================================================ overview
// One Engine runs one cheat file (trainer.json + sigs.ini, docs/platform/CHEAT_FILE.md) against one
// game process, from outside the game (ReadProcessMemory / WriteProcessMemory). Only a cheat file that
// names an in-game helper (trainer.plugin) has a DLL of its own loaded into the game, on attach; its
// cheats are ordinary values in a block the helper shares (CHEAT_FILE.md, "In-game helpers").
//
//   paradox::EngineOptions opt;
//   opt.cheatFile = L"games/test-target/trainer.json";
//   paradox::Engine engine(opt);
//   if (!engine.start()) { /* engine.status().fileProblems says why (bad cheat file) */ }
//   const paradox::CheatFile& cf = engine.file();   // build the menu from cf.categories / cf.cheats
//   ...
//   // UI thread, every frame or 4 times a second:
//   paradox::EngineStatus st = engine.status();      // cheap copy; st.revision changes on any change
//   std::vector<paradox::ValueState> vals = engine.readValues();   // live values, 4 Hz is plenty
//   // on user input:
//   paradox::CommandResult r = engine.toggle("freeze_gold", true);  // r.ok, r.message for a toast
//   engine.setNumber("gold", int64_t{5000});
//   engine.press("add_gold_100");
//   engine.select("difficulty", 2);
//   ...
//   engine.stop();   // or let the destructor do it: unfreezes, restores patches, removes hotkeys
//
// ============================================================================ threading
// - start() spawns one engine thread. Every 100 ms it: checks the process (exit, restart, anti-cheat
//   modules every 2 s), waits for / attaches to the game (search by exe name every 500 ms), and
//   writes every frozen value (so freeze runs at 10 Hz). Attaching (reading the module image and
//   resolving signatures) happens on this thread, outside the engine lock.
// - Every public member function is thread-safe. Commands (toggle, setNumber, press, select) run
//   synchronously on the calling thread and return when the memory write is done (microseconds).
// - Hotkeys run on a HotkeyManager thread (RegisterHotKey on a hidden window, low-level keyboard
//   hook as fallback) and call the same commands.
// - status() and readValues() return copies; nothing returned refers to engine internals except
//   file(), which is immutable after start().
//
// ============================================================================ the UI contract
// - Menu: one card per cf.categories entry (in order), one row per cheat with that category (in
//   file order), using cheat.control: toggle, number, slider, button, select.
// - Live values: readValues() gives every value of cf.values (ValueState.text is display-ready).
//   The value a cheat shows is the one named by cheat.value.
// - Status bar: st.state / st.message (waiting, attached, refused), st.build (verified or not, with
//   st.buildLabel), st.signaturesOk / st.signaturesTotal ("9/11 ok") with st.signatures for the
//   details, st.multiplayer and st.onlineSession, st.antiCheat when refused.
// - Unavailable cheats: CheatState.available == false; show the row disabled with
//   CheatState.reason on hover. Cheats are never hidden.
// - Toggle rows show CheatState.on; select rows CheatState.selected; number and slider rows may
//   show CheatState.controlValue (last value applied). Before showing cheat.warning, the UI asks;
//   the engine does not.
// - Hotkeys: CheatState.hotkey is the active key text ("" if none), CheatState.hotkeyStatus
//   "registered", "keyboard hook", "invalid: ..." or "off". A hotkey flips a toggle, fires a
//   button, applies a number/slider's controlValue (set it with setControlValue) and steps a
//   select to its next option. setHotkey() changes a cheat's key at runtime (the hotkey editor).
//
// ============================================================================ safety
// - The engine refuses to attach while a known anti-cheat module is loaded in the game (list in
//   process.h, knownAntiCheatModules()) and says so in st.antiCheat / st.message.
// - multiplayer "blocked": while setOnlineSession(true) is in effect (hook point for a future
//   online-session detector; default false) every cheat is turned off and unavailable.
// - On detach (stop(), destruction, detach(), the game exiting) every toggle goes off: frozen values
//   stop and every patch is restored to its original bytes; values written by set/add/bits stay as
//   they are. The online block goes further and runs each toggle's off action (writes 'off',
//   clears bits, restores patches).
// - action "plugin" cheats are listed but unavailable ("plugin required: ..."): plugins come later.
//
// ============================================================================ setting up ahead of time
// - arm(), armNumber() and armSelect() note what a cheat should do while it cannot run yet: before the
//   game is started, or while no save is open. The engine applies each one by itself as soon as its
//   cheat becomes available, once; CheatState.armed says it is still to come.
// - CheatState.armable says a cheat can be set up now. Buttons cannot (they act on the moment), nor can
//   anything this game version does not have, nor anything while an online session blocks the cheats.
// - In a trainer without an in-game helper a value may be readable before a save is open, as 0. A freeze
//   without 'to' and a number wait there until the value is not 0.
// - A command that works on the cheat (toggle, setNumber, select) replaces what was set up for it.
//
// ============================================================================ capture signatures
// A value whose address uses a kind = capture signature (sigs.h, CHEAT_FILE.md) points at an object
// that no global leads to. On attach the engine hooks the signature's code site (only for captures
// that a cheat uses): a 5-byte jump to a small code cave that notes the register and counts the
// hit. The hook goes in and comes out with the game's threads suspended, and comes out on every
// detach (stop(), destruction, detach(), a switch of process); the cave stays allocated.
// - Until the site has run, and whenever the signature's 'live' time has passed without a hit, the
//   value is unavailable: ValueState.waiting / CheatState.waiting are set and the reason is one of
//   the kCapture... sentences below (plain text for the player). The engine does not read or write
//   through the pointer in that state; frozen values pause and continue by themselves, and commands
//   and hotkeys answer with the reason.
// - With 'live' set, every write through the pointer (a command, a hotkey, a frozen value) first
//   watches the site run once more and then writes at once: a few microseconds after the game used
//   the pointer, not up to 'live' milliseconds later. A command waits at most 150 ms for that, a
//   freeze 30 ms per tick; when the site does not run in that time nothing is written (the command
//   answers with the "stopped using this value" reason, the freeze tries again next tick).
// - While cheats are blocked by an online session (multiplayer: blocked), the hooks are taken out
//   and put back when the session ends.
// - SignatureState shows the hook: isCapture, capture ("waiting", "live", "stale", "hooking",
//   "failed: ..."), captured (the pointer) and captureHits.
// - A patch cheat whose bytes overlap a capture's stolen bytes is a cheat file error: at attach the
//   engine installs neither, and both are unavailable.
#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "paradox/cheatfile.h"
#include "paradox/types.h"

namespace paradox {

struct EngineOptions {
    std::filesystem::path cheatFile;   // trainer.json
    uint32_t pid = 0;                  // 0: wait for game.process by name; else attach to exactly this process
    bool hotkeys = true;               // register the cheat file's hotkeys (global)
    int tickMs = 100;                  // engine thread period; freeze writes once per tick
};

enum class EngineState : uint8_t {
    Stopped,    // start() not called, or stop() done
    BadFile,    // the cheat file has errors (status().fileProblems)
    Waiting,    // waiting for the game process
    Attached,   // attached; cheats can be used
    Refused,    // the process is running but the engine will not touch it (anti-cheat, wrong exe)
    Detached,   // detach() was called; attach() resumes
};
const char* engineStateName(EngineState s);   // "stopped", "bad file", "waiting", "attached", "refused", "detached"

enum class BuildCheck : uint8_t { Unknown, Verified, NotVerified };

// Reasons (CheatState.reason, ValueState.error, CommandResult.message) of a value that waits for a
// capture signature. Plain sentences for the player.
inline constexpr const char* kCaptureWaiting = "Waiting for the game to use this value; open a save and play for a moment";
inline constexpr const char* kCaptureStale = "The game has stopped using this value; it comes back when you play again";
inline constexpr const char* kCaptureHooking = "Getting ready to read this value from the game; this takes a moment";
inline constexpr const char* kCaptureFailed = "This value cannot be read in this version of the game; the trainer needs an update";

struct SignatureState {
    std::string name;
    std::string status;          // "Ok", "Manual", "Not found", "Ambiguous", "Bad resolve", "Unresolved"
    bool ok = false;
    bool required = false;
    bool isValue = false;        // kind = value
    bool isCapture = false;      // kind = capture ('result' is the address of the code site)
    uint64_t result = 0;         // address or value
    std::string capture;         // captures: "off" (no cheat uses it), "hooking", "failed: <why>", "waiting"
                                 // (the site has not run yet), "live", "stale" (no hit within 'live')
    uint64_t captured = 0;       // captures: the pointer last captured (0 = none yet)
    uint64_t captureHits = 0;    // captures: how often the site has run since the hook went in
    std::string error;
    std::vector<std::string> usedBy;   // "value gold", "cheat no_reload"
};

struct CheatState {
    std::string id;
    bool available = false;
    std::string reason;                  // why it is unavailable (empty when available)
    bool waiting = false;                // unavailable only until the game uses the value (a capture
                                         // signature has not fired or is not live): show it as "waiting",
                                         // not as an error; 'reason' is a sentence for the player
    bool on = false;                     // toggles
    bool armable = false;                // it cannot run now, but can be set up to (see "setting up ahead of time")
    bool armed = false;                  // set up: a toggle that turns on, or a number or option that is applied, later
    std::optional<double> armedNumber;   // the number that is applied then
    int selected = -1;                   // selects: index of the option last applied (or set up)
    std::optional<double> controlValue;  // number/slider: last value applied or set
    std::string lastError;               // last command failure ("" after a success)
    std::string hotkey;                  // active hotkey text
    std::string hotkeyStatus;            // "registered", "keyboard hook", "invalid: ...", "off"
};

struct ValueState {
    std::string name;
    ValueType type = ValueType::I32;
    bool ok = false;
    uint64_t address = 0;
    Scalar value;
    std::string text;                    // formatted value, "" when !ok
    std::string error;                   // why it cannot be read
    bool waiting = false;                // the value waits for a capture signature (see CheatState.waiting)
};

struct EngineStatus {
    uint64_t revision = 0;               // changes whenever anything below changes
    EngineState state = EngineState::Stopped;
    std::string message;                 // one line for the status bar
    bool processFound = false;
    uint32_t pid = 0;
    std::string exePath;                 // UTF-8
    int attachCount = 0;                 // successful attaches so far (restarts increase it)
    BuildCheck build = BuildCheck::Unknown;
    std::string buildLabel;              // the matching builds[] label, or "not verified on this game version"
    uint32_t peTimestamp = 0, sizeOfImage = 0;
    int signaturesOk = 0, signaturesTotal = 0;   // signatures the file uses
    std::vector<SignatureState> signatures;
    std::string antiCheat;               // refused because of: "EasyAntiCheat (EasyAntiCheat_x64.dll)"
    Multiplayer multiplayer = Multiplayer::Blocked;
    bool onlineSession = false;          // as set by setOnlineSession()
    bool cheatsBlocked = false;          // multiplayer blocked and online session detected
    std::vector<CheatState> cheats;      // same order as file().cheats
    std::vector<Problem> fileProblems;   // validation errors and warnings of the cheat file
    std::vector<std::string> log;        // recent engine messages, oldest first
};

struct CommandResult {
    bool ok = false;
    std::string message;                 // what happened, or why not
};

class Engine {
public:
    explicit Engine(EngineOptions options);
    ~Engine();                           // stop()
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // Loads and validates the cheat file and its sigs.ini, registers hotkeys and starts the engine
    // thread. Returns false (state BadFile) when the file has errors.
    bool start();
    // Detaches (restoring patches, unfreezing), stops hotkeys and the engine thread. Idempotent.
    void stop();

    const CheatFile& file() const;       // valid after start() (even when it failed)
    EngineStatus status() const;
    std::vector<ValueState> readValues();
    std::optional<ValueState> readValue(const std::string& valueName);

    // Commands. Each returns ok or the reason it did nothing.
    CommandResult toggle(const std::string& cheatId, bool on);                 // toggle cheats
    CommandResult setNumber(const std::string& cheatId, double value);         // number/slider: apply now
    CommandResult setNumber(const std::string& cheatId, int64_t value);        // exact for 64-bit integers
    CommandResult setControlValue(const std::string& cheatId, double value);   // number/slider: store for the hotkey
    CommandResult press(const std::string& cheatId);   // button: fire; toggle: flip; number/slider: apply
                                                       // controlValue; select: next option
    CommandResult select(const std::string& cheatId, int optionIndex);         // select: apply option
    CommandResult setHotkey(const std::string& cheatId, const std::string& hotkeyText);   // "" removes it

    // Setting up ahead of time: applied when the cheat becomes available.
    CommandResult arm(const std::string& cheatId, bool on = true);             // toggle; false takes any setup back
    CommandResult armNumber(const std::string& cheatId, double value);         // number/slider with action set
    CommandResult armSelect(const std::string& cheatId, int optionIndex);

    // Safety hook point: an online-session detector reports here (multiplayer "blocked" games).
    void setOnlineSession(bool detected);

    // Lifecycle control.
    void detach();                       // restore everything and stay detached until attach()
    void attach();                       // resume attaching (after detach())
    void setTargetPid(uint32_t pid);     // switch to another process id (0 = by name)

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace paradox
