#include "core/keys.h"

#include <windows.h>

#include <map>

#include "paradox/hotkeys.h"

namespace paradox::app {
namespace {

const std::map<uint32_t, std::string>& vkNames()
{
    static const std::map<uint32_t, std::string> names = [] {
        std::map<uint32_t, std::string> m;
        for (const std::string& name : hotkeyKeyNames())
            if (const auto hk = parseHotkey(name)) m.emplace(hk->vk, name);
        return m;
    }();
    return names;
}

}  // namespace

std::string keyNameForVk(uint32_t vk)
{
    const auto& m = vkNames();
    const auto it = m.find(vk);
    return it == m.end() ? std::string() : it->second;
}

bool isModifierVk(uint32_t vk)
{
    switch (vk) {
    case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL:
    case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT:
    case VK_MENU: case VK_LMENU: case VK_RMENU:
    case VK_LWIN: case VK_RWIN:
        return true;
    default:
        return false;
    }
}

CaptureResult captureKey(uint32_t vk, bool ctrl, bool shift, bool alt)
{
    CaptureResult r;
    if (isModifierVk(vk)) return r;
    const bool mods = ctrl || shift || alt;
    if (vk == VK_ESCAPE && !mods) {
        r.kind = CaptureResult::Kind::Cancel;
        return r;
    }
    if (vk == VK_BACK && !mods) {
        r.kind = CaptureResult::Kind::Clear;
        return r;
    }
    const std::string name = keyNameForVk(vk);
    if (name.empty()) {
        r.kind = CaptureResult::Kind::Unsupported;
        r.text = "This key cannot be a hotkey. Use F1-F24, letters, digits, the number pad or the navigation keys.";
        return r;
    }
    Hotkey hk;
    hk.ctrl = ctrl;
    hk.shift = shift;
    hk.alt = alt;
    hk.vk = vk;
    hk.key = name;
    r.kind = CaptureResult::Kind::Set;
    r.text = hk.text();
    return r;
}

}  // namespace paradox::app
