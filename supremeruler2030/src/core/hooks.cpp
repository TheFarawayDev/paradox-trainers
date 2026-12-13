// MinHook wrapper with a name registry (for the UI and orderly shutdown).
#include "core/core.h"

#include <windows.h>

#include <MinHook.h>

#include <mutex>

namespace sc::hooks {
namespace {

struct Hook {
    std::string name;
    uintptr_t   target = 0;
    bool        enabled = false;
};

std::mutex        g_mutex;
std::vector<Hook> g_hooks;
bool              g_initialized = false;

Hook* FindLocked(const char* name) {
    for (Hook& h : g_hooks)
        if (h.name == name) return &h;
    return nullptr;
}

bool SetEnabledLocked(Hook& h, bool on) {
    if (h.enabled == on) return true;
    const MH_STATUS st = on ? MH_EnableHook(reinterpret_cast<LPVOID>(h.target))
                            : MH_DisableHook(reinterpret_cast<LPVOID>(h.target));
    if (st != MH_OK && st != (on ? MH_ERROR_ENABLED : MH_ERROR_DISABLED)) {
        SC_ERROR("core", "hook %s: %s failed: %s", h.name.c_str(), on ? "enable" : "disable", MH_StatusToString(st));
        return false;
    }
    h.enabled = on;
    SC_DEBUG("core", "hook %s %s", h.name.c_str(), on ? "enabled" : "disabled");
    return true;
}

} // namespace

bool Init() {
    std::lock_guard lk(g_mutex);
    if (g_initialized) return true;
    const MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) {
        SC_ERROR("core", "MH_Initialize failed: %s", MH_StatusToString(st));
        return false;
    }
    g_initialized = true;
    return true;
}

void Shutdown() {
    std::lock_guard lk(g_mutex);
    if (!g_initialized) return;
    // Disable everything in one go (MinHook suspends threads once), then remove.
    MH_STATUS st = MH_DisableHook(MH_ALL_HOOKS);
    if (st != MH_OK && st != MH_ERROR_DISABLED)
        SC_WARN("core", "MH_DisableHook(all) failed: %s", MH_StatusToString(st));
    for (const Hook& h : g_hooks) {
        st = MH_RemoveHook(reinterpret_cast<LPVOID>(h.target));
        if (st != MH_OK) SC_WARN("core", "hook %s: remove failed: %s", h.name.c_str(), MH_StatusToString(st));
    }
    g_hooks.clear();
    st = MH_Uninitialize();
    if (st != MH_OK) SC_WARN("core", "MH_Uninitialize failed: %s", MH_StatusToString(st));
    g_initialized = false;
}

bool Create(const char* name, uintptr_t target, void* detour, void** original) {
    if (!name || !*name || !target || !detour) {
        SC_ERROR("core", "hook %s: invalid arguments", name ? name : "(null)");
        return false;
    }
    std::lock_guard lk(g_mutex);
    if (!g_initialized) {
        SC_ERROR("core", "hook %s: hooks::Init not called", name);
        return false;
    }
    if (FindLocked(name)) {
        SC_ERROR("core", "hook %s: already exists", name);
        return false;
    }
    const MH_STATUS st = MH_CreateHook(reinterpret_cast<LPVOID>(target), detour, original);
    if (st != MH_OK) {
        SC_ERROR("core", "hook %s at %p: create failed: %s", name, reinterpret_cast<void*>(target), MH_StatusToString(st));
        return false;
    }
    g_hooks.push_back(Hook{name, target, false});
    SC_INFO("core", "hook %s created at %p", name, reinterpret_cast<void*>(target));
    return true;
}

bool Enable(const char* name, bool on) {
    if (!name) return false;
    std::lock_guard lk(g_mutex);
    Hook* h = FindLocked(name);
    if (!h) {
        SC_ERROR("core", "hook %s: not found", name);
        return false;
    }
    return SetEnabledLocked(*h, on);
}

void EnableAll(bool on) {
    std::lock_guard lk(g_mutex);
    for (Hook& h : g_hooks) SetEnabledLocked(h, on);
}

std::vector<Info> List() {
    std::lock_guard lk(g_mutex);
    std::vector<Info> out;
    out.reserve(g_hooks.size());
    for (const Hook& h : g_hooks) out.push_back(Info{h.name, h.target, h.enabled});
    return out;
}

} // namespace sc::hooks
