// Paradox app: turning a key press into hotkey text for the hotkey editor.
#pragma once
#include <cstdint>
#include <string>

namespace paradox::app {

// The spec's key name for a Windows virtual-key code ("F1", "Num5", "PageUp"), "" when the key
// cannot be a hotkey (modifiers, Escape, media keys, ...). Uses the engine's key table.
std::string keyNameForVk(uint32_t vk);
bool isModifierVk(uint32_t vk);   // Ctrl, Shift, Alt, Windows keys (left/right/generic)

// What the hotkey editor does with one key press while it is capturing.
struct CaptureResult {
    enum class Kind : uint8_t { Ignore, Cancel, Clear, Set, Unsupported } kind = Kind::Ignore;
    std::string text;   // Set: the hotkey text ("Ctrl+Shift+F1"); Unsupported: the reason
};
// Esc (no modifiers) cancels, Backspace (no modifiers) clears, a modifier alone is ignored (the
// editor waits for the key), any other key with the held modifiers becomes the hotkey.
CaptureResult captureKey(uint32_t vk, bool ctrl, bool shift, bool alt);

}  // namespace paradox::app
