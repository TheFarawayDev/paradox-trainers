// In-game trainers ("plugins"): a trainer that is a DLL which runs inside the game and draws its
// own menu there (Supreme Ruler 2030). Paradox is its launcher: it starts the game through its
// store when needed, waits for the game window, loads the DLL and confirms that it is in.
//
// runPluginLoad is the whole sequence as plain logic over PluginOps, so tests drive it with fake
// operations; windowsPluginOps are the real ones. PluginLoader runs it on a worker thread and
// hands the window a status to draw.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace paradox::app {

enum class PluginStep : uint8_t { Idle, StartingGame, WaitingForGame, Settling, Loading, Loaded, Failed, Cancelled };

struct PluginStatus {
    PluginStep step = PluginStep::Idle;
    std::string message;        // one line for the user
    std::string hint;           // what to do about a failure ("" = nothing to add)
    uint32_t pid = 0;           // the game process, once known
    bool alreadyLoaded = false; // Loaded: it was in the game before this run
    bool startedGame = false;   // this run asked the store to start the game
};

struct PluginRequest {
    std::string exeName;                 // the game's process name, "SupremeRuler2030.exe"
    std::filesystem::path dll;           // the trainer DLL
    std::string gameName;                // for messages
    bool mayStartGame = true;            // false: only load into a game that is already running
    unsigned launchTimeoutMs = 120'000;  // process and main window
    unsigned settleMs = 5'000;           // let the game finish setting up its renderer after the window appears
    unsigned pollMs = 250;
};

// The machine. Every member must be set.
struct PluginOps {
    std::function<std::string(const std::filesystem::path& dll)> checkFile;   // "" or why the DLL cannot be used
    std::function<std::vector<uint32_t>(const std::string& exeName)> findProcesses;
    std::function<bool(uint32_t pid)> alive;
    std::function<bool(uint32_t pid)> hasMainWindow;
    std::function<std::string()> startGame;                                    // "" or why it could not be asked
    std::function<int(uint32_t pid, const std::filesystem::path& dll)> loaded; // 1 yes, 0 no, -1 cannot tell
    // Loads the DLL into the process. "" or the error; 'hint' gets advice for the user.
    std::function<std::string(uint32_t pid, const std::filesystem::path& dll, std::string& hint)> load;
    std::function<void(unsigned ms)> sleep;
    std::function<uint64_t()> nowMs;
};

// Runs the sequence to the end (Loaded, Failed or Cancelled) and returns the final status.
// 'progress' is called for every step on the way; 'cancel' is checked while waiting.
PluginStatus runPluginLoad(const PluginRequest& req, const PluginOps& ops, const std::function<void(const PluginStatus&)>& progress = {},
                           const std::atomic<bool>* cancel = nullptr);

// The real operations. 'startGame' asks the store to start the game ("" or an error).
PluginOps windowsPluginOps(std::function<std::string()> startGame);
// Whether the DLL (by file name) is loaded in a running process with this name: its pid, or 0.
uint32_t pluginLoadedIn(const std::string& exeName, const std::filesystem::path& dll);

// One load at a time, on a worker thread.
class PluginLoader {
public:
    PluginLoader() = default;
    ~PluginLoader();
    PluginLoader(const PluginLoader&) = delete;
    PluginLoader& operator=(const PluginLoader&) = delete;

    void start(const std::string& gameId, PluginRequest req, PluginOps ops);   // ignored while busy
    bool busy() const { return busy_.load(); }
    void cancel();                         // stops waiting; a load that already began still finishes
    void reset();                          // forget a finished run (not while busy)
    PluginStatus status() const;
    const std::string& gameId() const { return gameId_; }

private:
    mutable std::mutex mutex_;
    PluginStatus status_;
    std::string gameId_;
    std::thread worker_;
    std::atomic<bool> busy_{false}, cancel_{false};
};

}  // namespace paradox::app
