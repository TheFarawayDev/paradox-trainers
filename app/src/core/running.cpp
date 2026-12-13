#include "core/running.h"

#include <windows.h>

#include <tlhelp32.h>

#include <algorithm>
#include <chrono>
#include <map>

namespace paradox::app {

namespace {

std::string Lower(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

std::string Trim(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '"')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '"')) --b;
    return s.substr(a, b - a);
}

std::string Utf8(const wchar_t* w)
{
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

bool SameList(const std::vector<ProcessEntry>& a, const std::vector<ProcessEntry>& b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i].pid != b[i].pid || a[i].exe != b[i].exe) return false;
    return true;
}

}  // namespace

std::vector<ProcessEntry> listProcesses()
{
    std::vector<ProcessEntry> out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        if (pe.th32ProcessID == 0) continue;
        out.push_back(ProcessEntry{pe.th32ProcessID, Utf8(pe.szExeFile)});
    }
    CloseHandle(snap);
    std::sort(out.begin(), out.end(), [](const ProcessEntry& a, const ProcessEntry& b) { return a.pid < b.pid; });
    return out;
}

std::vector<ProcessEntry> parseProcessList(const std::string& text)
{
    std::vector<ProcessEntry> out;
    uint32_t next = 1000;
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find_first_of(",;", start);
        if (end == std::string::npos) end = text.size();
        std::string item = Trim(text.substr(start, end - start));
        if (!item.empty()) {
            ProcessEntry e;
            const size_t colon = item.rfind(':');
            if (colon != std::string::npos && colon + 1 < item.size() && item.size() - colon - 1 <= 9 &&
                item.find_first_not_of("0123456789", colon + 1) == std::string::npos) {
                e.pid = static_cast<uint32_t>(std::stoul(item.substr(colon + 1)));
                item = Trim(item.substr(0, colon));
            } else {
                e.pid = next;
            }
            ++next;
            e.exe = item;
            if (!e.exe.empty()) out.push_back(e);
        }
        start = end + 1;
    }
    return out;
}

std::vector<RunningGame> matchRunning(const std::vector<LibraryGame>& games, const std::vector<ProcessEntry>& processes)
{
    // exe name (lower case) -> lowest pid
    std::map<std::string, uint32_t> byName;
    for (const ProcessEntry& p : processes) {
        const std::string k = Lower(p.exe);
        auto it = byName.find(k);
        if (it == byName.end() || p.pid < it->second) byName[k] = p.pid;
    }
    std::vector<RunningGame> out;
    for (const LibraryGame& g : games) {
        std::vector<std::string> names;
        if (!g.entry.process.empty()) names.push_back(Lower(g.entry.process));
        if (!g.exe.empty()) names.push_back(Lower(pathToUtf8(g.exe.filename())));
        for (const std::string& n : names) {
            auto it = byName.find(n);
            if (it == byName.end()) continue;
            RunningGame r;
            r.gameId = g.entry.id;
            r.name = g.entry.name;
            r.exe = g.entry.process.empty() ? pathToUtf8(g.exe.filename()) : g.entry.process;
            r.pid = it->second;
            r.hasTrainer = g.hasTrainer();
            out.push_back(std::move(r));
            break;
        }
    }
    return out;
}

const RunningGame* findRunning(const std::vector<RunningGame>& running, const std::string& gameId)
{
    for (const RunningGame& r : running)
        if (r.gameId == gameId) return &r;
    return nullptr;
}

RunningChange diffRunning(const std::vector<RunningGame>& before, const std::vector<RunningGame>& after)
{
    RunningChange c;
    for (const RunningGame& a : after) {
        const RunningGame* b = findRunning(before, a.gameId);
        if (!b || b->pid != a.pid) c.started.push_back(a);
    }
    for (const RunningGame& b : before) {
        const RunningGame* a = findRunning(after, b.gameId);
        if (!a || a->pid != b.pid) c.stopped.push_back(b);
    }
    return c;
}

// ---------------------------------------------------------------- watcher
ProcessWatcher::ProcessWatcher(Provider provider, unsigned intervalMs) : provider_(std::move(provider)), intervalMs_(intervalMs)
{
    pollNow();
    if (intervalMs_ > 0) thread_ = std::thread([this] { run(); });
}

ProcessWatcher::~ProcessWatcher()
{
    {
        std::lock_guard<std::mutex> lock(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void ProcessWatcher::store(std::vector<ProcessEntry> list)
{
    std::lock_guard<std::mutex> lock(mu_);
    if (revision_ != 0 && SameList(list, list_)) return;
    list_ = std::move(list);
    ++revision_;
}

void ProcessWatcher::pollNow()
{
    if (provider_) store(provider_());
    else store({});
}

void ProcessWatcher::run()
{
    std::unique_lock<std::mutex> lock(mu_);
    while (!stop_) {
        if (cv_.wait_for(lock, std::chrono::milliseconds(intervalMs_), [this] { return stop_; })) break;
        lock.unlock();
        std::vector<ProcessEntry> list = provider_ ? provider_() : std::vector<ProcessEntry>{};
        store(std::move(list));
        lock.lock();
    }
}

std::vector<ProcessEntry> ProcessWatcher::snapshot(uint64_t* revision) const
{
    std::lock_guard<std::mutex> lock(mu_);
    if (revision) *revision = revision_;
    return list_;
}

uint64_t ProcessWatcher::revision() const
{
    std::lock_guard<std::mutex> lock(mu_);
    return revision_;
}

}  // namespace paradox::app
