// Paradox app: which library games are running right now.
//
// Only process NAMES are read (a Toolhelp snapshot, the same source as the engine's
// findProcessesByName): no process is opened, read or written here. Attaching stays the engine's
// job, and only for the trainer the user opened.
//
//   ProcessWatcher  background thread; asks its provider for the process list every interval and
//                   keeps the latest list with a revision number. The window passes listProcesses;
//                   the render harness and the tests pass a fixed list (never the real machine).
//   matchRunning    library games whose exe name is in a process list (case-insensitive).
//   diffRunning     what started and what stopped between two matches (toasts, auto-open).
#pragma once
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/library.h"

namespace paradox::app {

struct ProcessEntry {
    uint32_t pid = 0;
    std::string exe;   // exe file name, UTF-8 ("SupremeRuler2030.exe")
};

// Every process of this session's machine by name (Toolhelp snapshot). Empty when it fails.
std::vector<ProcessEntry> listProcesses();
// Harness and test fixture: "A.exe,B.exe" or "A.exe:1234,B.exe" (pids default to 1000, 1001, ...).
std::vector<ProcessEntry> parseProcessList(const std::string& text);

struct RunningGame {
    std::string gameId;
    std::string name;
    std::string exe;
    uint32_t pid = 0;
    bool hasTrainer = false;
};
// One entry per library game with a matching process (the lowest pid when several run). Games
// keep library order. A game matches on its catalog process name, or the file name of its exe
// (games added by hand).
std::vector<RunningGame> matchRunning(const std::vector<LibraryGame>& games, const std::vector<ProcessEntry>& processes);
const RunningGame* findRunning(const std::vector<RunningGame>& running, const std::string& gameId);

struct RunningChange {
    std::vector<RunningGame> started;   // in 'after' but not in 'before'
    std::vector<RunningGame> stopped;   // in 'before' but not in 'after'
    bool empty() const { return started.empty() && stopped.empty(); }
};
// A game whose pid changed (restarted between two polls) counts as stopped and started.
RunningChange diffRunning(const std::vector<RunningGame>& before, const std::vector<RunningGame>& after);

class ProcessWatcher {
public:
    using Provider = std::function<std::vector<ProcessEntry>()>;
    // Polls 'provider' once right away (so the first list is there before the first frame), then
    // every 'intervalMs' on a background thread. intervalMs 0: no thread (fixed lists).
    ProcessWatcher(Provider provider, unsigned intervalMs);
    ~ProcessWatcher();
    ProcessWatcher(const ProcessWatcher&) = delete;
    ProcessWatcher& operator=(const ProcessWatcher&) = delete;

    // The latest list; 'revision' changes when the list's names or pids change.
    std::vector<ProcessEntry> snapshot(uint64_t* revision = nullptr) const;
    uint64_t revision() const;
    void pollNow();   // refresh on the calling thread (Scan again)

private:
    void run();
    void store(std::vector<ProcessEntry> list);

    Provider provider_;
    unsigned intervalMs_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    bool stop_ = false;
    std::vector<ProcessEntry> list_;
    uint64_t revision_ = 0;
    std::thread thread_;
};

}  // namespace paradox::app
