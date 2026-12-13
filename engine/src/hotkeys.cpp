// Global hotkeys: see paradox/hotkeys.h.
#include "paradox/hotkeys.h"

#include <windows.h>

#include <atomic>
#include <future>
#include <map>
#include <mutex>
#include <thread>

namespace paradox {

namespace {

struct KeyName {
    std::string name;
    uint32_t vk;
};

const std::vector<KeyName>& keyTable()
{
    static const std::vector<KeyName> table = [] {
        std::vector<KeyName> t;
        for (int i = 1; i <= 24; ++i) t.push_back({"F" + std::to_string(i), static_cast<uint32_t>(VK_F1 + i - 1)});
        for (char c = 'A'; c <= 'Z'; ++c) t.push_back({std::string(1, c), static_cast<uint32_t>(c)});
        for (char c = '0'; c <= '9'; ++c) t.push_back({std::string(1, c), static_cast<uint32_t>(c)});
        for (int i = 0; i <= 9; ++i) t.push_back({"Num" + std::to_string(i), static_cast<uint32_t>(VK_NUMPAD0 + i)});
        const KeyName rest[] = {
            {"NumAdd", VK_ADD}, {"NumSub", VK_SUBTRACT}, {"NumMul", VK_MULTIPLY}, {"NumDiv", VK_DIVIDE},
            {"NumDot", VK_DECIMAL}, {"Insert", VK_INSERT}, {"Delete", VK_DELETE}, {"Home", VK_HOME},
            {"End", VK_END}, {"PageUp", VK_PRIOR}, {"PageDown", VK_NEXT}, {"Up", VK_UP}, {"Down", VK_DOWN},
            {"Left", VK_LEFT}, {"Right", VK_RIGHT}, {"Space", VK_SPACE}, {"Tab", VK_TAB},
            {"Backspace", VK_BACK}, {"Enter", VK_RETURN}, {"Pause", VK_PAUSE},
        };
        for (const KeyName& k : rest) t.push_back(k);
        return t;
    }();
    return table;
}

const KeyName* findKey(std::string_view name)
{
    for (const KeyName& k : keyTable())
        if (k.name == name) return &k;
    return nullptr;
}

// Splits "Ctrl+Shift+F1" into modifiers and key; false when the shape does not match the spec.
bool split(std::string_view text, std::vector<std::string_view>& mods, std::string_view& key)
{
    mods.clear();
    size_t start = 0;
    for (;;) {
        const size_t plus = text.find('+', start);
        if (plus == std::string_view::npos) {
            key = text.substr(start);
            break;
        }
        mods.push_back(text.substr(start, plus - start));
        start = plus + 1;
    }
    if (mods.size() > 3) return false;
    for (std::string_view m : mods)
        if (m != "Ctrl" && m != "Shift" && m != "Alt") return false;
    return findKey(key) != nullptr;
}

constexpr UINT kMsgRun = WM_APP + 1;     // lParam: std::function<void()>* to run on the thread
constexpr UINT kMsgFire = WM_APP + 2;    // wParam: hotkey id (hook mode)
const wchar_t* kWindowClass = L"ParadoxEngineHotkeyWindow";

}  // namespace

std::string Hotkey::text() const
{
    std::string out;
    if (ctrl) out += "Ctrl+";
    if (shift) out += "Shift+";
    if (alt) out += "Alt+";
    return out + key;
}

const std::vector<std::string>& hotkeyKeyNames()
{
    static const std::vector<std::string> names = [] {
        std::vector<std::string> n;
        for (const KeyName& k : keyTable()) n.push_back(k.name);
        return n;
    }();
    return names;
}

bool isHotkeyText(std::string_view text)
{
    std::vector<std::string_view> mods;
    std::string_view key;
    return split(text, mods, key);
}

std::optional<Hotkey> parseHotkey(std::string_view text, std::string* err)
{
    std::vector<std::string_view> mods;
    std::string_view key;
    if (!split(text, mods, key)) {
        if (err) *err = "\"" + std::string(text) + "\" is not a hotkey like F1, Ctrl+F2 or Shift+Num5";
        return std::nullopt;
    }
    Hotkey hk;
    for (std::string_view m : mods) {
        bool& flag = m == "Ctrl" ? hk.ctrl : m == "Shift" ? hk.shift : hk.alt;
        if (flag) {
            if (err) *err = "hotkey " + std::string(text) + " repeats a modifier";
            return std::nullopt;
        }
        flag = true;
    }
    const KeyName* k = findKey(key);
    hk.vk = k->vk;
    hk.key = k->name;
    return hk;
}

bool hotkeyMatches(const Hotkey& hk, uint32_t vk, bool ctrl, bool shift, bool alt)
{
    return hk.vk == vk && hk.ctrl == ctrl && hk.shift == shift && hk.alt == alt;
}

// ------------------------------------------------------------------ manager
struct HotkeyManager::Impl {
    struct Entry {
        Hotkey hk;
        Callback cb;
        Mode mode = Mode::None;
        bool down = false;   // hook mode: fire once per press
    };

    std::thread thread;
    HWND hwnd = nullptr;
    HHOOK hook = nullptr;              // only touched on the manager thread
    std::atomic<bool> hookOn{false};   // mirror of 'hook != nullptr' for other threads
    std::atomic<bool> running{false};
    mutable std::mutex mutex;
    std::map<int, Entry> entries;
    int nextId = 1;

    static std::atomic<Impl*> hookOwner;

    // Runs fn on the manager thread and waits for it.
    void run(const std::function<void()>& fn)
    {
        if (!hwnd) return;
        std::function<void()> copy = fn;
        SendMessageW(hwnd, kMsgRun, 0, reinterpret_cast<LPARAM>(&copy));
    }

    void updateHook()   // manager thread
    {
        bool need = false;
        {
            std::lock_guard lk(mutex);
            for (const auto& [id, e] : entries)
                if (e.mode == Mode::Hook) need = true;
        }
        if (need && !hook) {
            Impl* expected = nullptr;
            if (hookOwner.compare_exchange_strong(expected, this))
                hook = SetWindowsHookExW(WH_KEYBOARD_LL, &Impl::hookProc, GetModuleHandleW(nullptr), 0);
            if (!hook && hookOwner.load() == this) hookOwner.store(nullptr);
        } else if (!need && hook) {
            UnhookWindowsHookEx(hook);
            hook = nullptr;
            hookOwner.store(nullptr);
        }
        hookOn = hook != nullptr;
    }

    static LRESULT CALLBACK hookProc(int code, WPARAM wp, LPARAM lp)
    {
        Impl* self = hookOwner.load();
        if (code == HC_ACTION && self) {
            const auto* kb = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lp);
            const bool isDown = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
            const bool isUp = wp == WM_KEYUP || wp == WM_SYSKEYUP;
            if ((isDown || isUp) && !(kb->flags & LLKHF_INJECTED)) {
                const bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
                const bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
                const bool alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0 || (kb->flags & LLKHF_ALTDOWN);
                std::lock_guard lk(self->mutex);
                for (auto& [id, e] : self->entries) {
                    if (e.mode != Mode::Hook || e.hk.vk != kb->vkCode) continue;
                    if (isUp) { e.down = false; continue; }
                    if (!e.down && hotkeyMatches(e.hk, kb->vkCode, ctrl, shift, alt)) {
                        e.down = true;
                        PostMessageW(self->hwnd, kMsgFire, static_cast<WPARAM>(id), 0);
                    }
                }
            }
        }
        return CallNextHookEx(nullptr, code, wp, lp);
    }

    void fire(int id)   // manager thread
    {
        Callback cb;
        {
            std::lock_guard lk(mutex);
            auto it = entries.find(id);
            if (it == entries.end()) return;
            cb = it->second.cb;
        }
        if (cb) cb();
    }

    static LRESULT CALLBACK wndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
    {
        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (self) {
            if (msg == kMsgRun) {
                (*reinterpret_cast<std::function<void()>*>(lp))();
                return 0;
            }
            if (msg == WM_HOTKEY || msg == kMsgFire) {
                self->fire(static_cast<int>(wp));
                return 0;
            }
        }
        return DefWindowProcW(h, msg, wp, lp);
    }

    void threadMain(std::promise<bool>* ready)
    {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof wc;
        wc.lpfnWndProc = &Impl::wndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = kWindowClass;
        RegisterClassExW(&wc);   // fails harmlessly when already registered
        hwnd = CreateWindowExW(0, kWindowClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
        if (!hwnd) {
            ready->set_value(false);
            return;
        }
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        ready->set_value(true);
        MSG m;
        while (GetMessageW(&m, nullptr, 0, 0) > 0) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        // cleanup on this thread
        {
            std::lock_guard lk(mutex);
            for (auto& [id, e] : entries)
                if (e.mode == Mode::Registered) UnregisterHotKey(hwnd, id);
            entries.clear();
        }
        if (hook) {
            UnhookWindowsHookEx(hook);
            hook = nullptr;
            hookOwner.store(nullptr);
        }
        hookOn = false;
        DestroyWindow(hwnd);
        hwnd = nullptr;
    }
};

std::atomic<HotkeyManager::Impl*> HotkeyManager::Impl::hookOwner{nullptr};

HotkeyManager::HotkeyManager() : impl_(std::make_unique<Impl>()) {}

HotkeyManager::~HotkeyManager() { stop(); }

bool HotkeyManager::start()
{
    if (impl_->running) return true;
    std::promise<bool> ready;
    auto fut = ready.get_future();
    impl_->thread = std::thread([this, &ready] { impl_->threadMain(&ready); });
    if (!fut.get()) {
        impl_->thread.join();
        return false;
    }
    impl_->running = true;
    return true;
}

void HotkeyManager::stop()
{
    if (!impl_ || !impl_->running) return;
    impl_->running = false;
    PostMessageW(impl_->hwnd, WM_QUIT, 0, 0);
    if (impl_->thread.joinable()) impl_->thread.join();
}

bool HotkeyManager::running() const { return impl_->running; }

int HotkeyManager::add(const Hotkey& hk, Callback cb, bool forceHook)
{
    if (!impl_->running) return 0;
    int id = 0;
    impl_->run([&] {
        {
            std::lock_guard lk(impl_->mutex);
            id = impl_->nextId++;
        }
        Impl::Entry e;
        e.hk = hk;
        e.cb = std::move(cb);
        UINT mods = MOD_NOREPEAT;
        if (hk.ctrl) mods |= MOD_CONTROL;
        if (hk.shift) mods |= MOD_SHIFT;
        if (hk.alt) mods |= MOD_ALT;
        if (!forceHook && RegisterHotKey(impl_->hwnd, id, mods, hk.vk)) e.mode = Mode::Registered;
        else e.mode = Mode::Hook;
        {
            std::lock_guard lk(impl_->mutex);
            impl_->entries[id] = std::move(e);
        }
        impl_->updateHook();
    });
    return id;
}

void HotkeyManager::remove(int id)
{
    if (!impl_->running) return;
    impl_->run([&] {
        {
            std::lock_guard lk(impl_->mutex);
            auto it = impl_->entries.find(id);
            if (it == impl_->entries.end()) return;
            if (it->second.mode == Mode::Registered) UnregisterHotKey(impl_->hwnd, id);
            impl_->entries.erase(it);
        }
        impl_->updateHook();
    });
}

void HotkeyManager::clear()
{
    if (!impl_->running) return;
    impl_->run([&] {
        {
            std::lock_guard lk(impl_->mutex);
            for (auto& [id, e] : impl_->entries)
                if (e.mode == Mode::Registered) UnregisterHotKey(impl_->hwnd, id);
            impl_->entries.clear();
        }
        impl_->updateHook();
    });
}

HotkeyManager::Mode HotkeyManager::mode(int id) const
{
    std::lock_guard lk(impl_->mutex);
    auto it = impl_->entries.find(id);
    return it == impl_->entries.end() ? Mode::None : it->second.mode;
}

bool HotkeyManager::hookInstalled() const
{
    return impl_->hookOn.load();
}

}  // namespace paradox
