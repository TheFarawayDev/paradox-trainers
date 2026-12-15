// Paradox app: hotkey sounds. A cheat switched with its hotkey while the game is in front cannot
// be seen in Paradox, so a short tone says what happened: one for on, one for off, and a lower
// one when the key could not do anything (the cheat is unavailable or still waiting).
//
// Nothing here makes a sound. hotkeyTone() reads two engine statuses and says which tone, if any,
// the change between them deserves; toneWav() builds the tone as a WAV file in memory (a sine
// with a soft start and end, no sound files). The window plays it (main.cpp); the render harness
// and the tests never do.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "paradox/engine.h"

namespace paradox::app {

enum class Tone : uint8_t { None, On, Off, Fail };

// The tone for what happened between two statuses of the same engine, taken a moment apart with
// no command from the window in between (the window leaves its own clicks out by taking a fresh
// 'before' after each of them). Only while attached, on the same process, with cheats not blocked:
//   On    a switch went on, or a list moved to another option
//   Off   a switch went off
//   Fail  a command was refused: the engine's log gained "<cheat id>: <reason>" and that reason
//         is the cheat's last error (a frozen value that cannot be written reports differently
//         and makes no sound)
Tone hotkeyTone(const EngineStatus& before, const EngineStatus& after);

// How many lines the engine's log gained from 'before' to 'after'. The log keeps only its newest
// lines, so the old ones may have moved up or dropped out at the front.
size_t newLogLines(const std::vector<std::string>& before, const std::vector<std::string>& after);

inline constexpr uint32_t kToneRate = 44100;   // samples per second, 16-bit mono
// The tone as a complete WAV file (RIFF header and samples); empty for Tone::None.
std::vector<uint8_t> toneWav(Tone tone);
// Its samples alone (what the tests look at).
std::vector<int16_t> toneSamples(Tone tone);

}  // namespace paradox::app
