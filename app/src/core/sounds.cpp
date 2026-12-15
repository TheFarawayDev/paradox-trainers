#include "core/sounds.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace paradox::app {
namespace {

// The log line of a refused command is "HH:MM:SS <cheat id>: <reason>" (the engine's addLog).
constexpr size_t kLogStamp = 9;

struct Note {
    double hz;
    double ms;
};

constexpr double kPi = 3.14159265358979323846;
constexpr double kPeak = 0.22;       // of full scale: clearly there, never loud
constexpr double kAttackMs = 8.0;    // soft start, so there is no click
constexpr double kReleaseMs = 40.0;  // and a soft end

void addNote(std::vector<int16_t>& out, const Note& n)
{
    const size_t count = static_cast<size_t>(std::lround(n.ms * kToneRate / 1000.0));
    const double attack = kAttackMs * kToneRate / 1000.0, release = std::min(kReleaseMs, n.ms * 0.6) * kToneRate / 1000.0;
    for (size_t i = 0; i < count; ++i) {
        const double fromEnd = static_cast<double>(count - 1 - i);
        double env = 1.0;
        if (static_cast<double>(i) < attack) env = 0.5 - 0.5 * std::cos(kPi * static_cast<double>(i) / attack);
        if (fromEnd < release) env = std::min(env, 0.5 - 0.5 * std::cos(kPi * fromEnd / release));
        const double v = std::sin(2.0 * kPi * n.hz * static_cast<double>(i) / kToneRate) * env * kPeak;
        out.push_back(static_cast<int16_t>(std::lround(v * 32767.0)));
    }
}

void put16(std::vector<uint8_t>& b, uint16_t v)
{
    b.push_back(static_cast<uint8_t>(v & 0xFF));
    b.push_back(static_cast<uint8_t>(v >> 8));
}

void put32(std::vector<uint8_t>& b, uint32_t v)
{
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xFF));
}

void putTag(std::vector<uint8_t>& b, const char* tag)
{
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(tag[i]));
}

}  // namespace

size_t newLogLines(const std::vector<std::string>& before, const std::vector<std::string>& after)
{
    // 'after' is 'before' with k lines added at the end and, when the log was full, lines dropped
    // at the front: without its last k lines it is the end of 'before'. The smallest such k.
    for (size_t k = after.size() > before.size() ? after.size() - before.size() : 0; k <= after.size(); ++k) {
        const size_t kept = after.size() - k;
        if (std::equal(after.begin(), after.begin() + static_cast<std::ptrdiff_t>(kept), before.end() - static_cast<std::ptrdiff_t>(kept))) return k;
    }
    return after.size();
}

Tone hotkeyTone(const EngineStatus& before, const EngineStatus& after)
{
    if (before.revision == after.revision) return Tone::None;
    if (before.state != EngineState::Attached || after.state != EngineState::Attached) return Tone::None;
    if (before.pid != after.pid || before.attachCount != after.attachCount) return Tone::None;
    if (before.cheatsBlocked || after.cheatsBlocked) return Tone::None;
    if (before.cheats.size() != after.cheats.size()) return Tone::None;

    bool on = false, off = false;
    for (size_t i = 0; i < after.cheats.size(); ++i) {
        const CheatState& b = before.cheats[i];
        const CheatState& a = after.cheats[i];
        if (a.id != b.id) return Tone::None;
        if (a.on && !b.on) on = true;
        if (!a.on && b.on) off = true;
        if (a.selected != b.selected && a.selected >= 0) on = true;
    }
    if (on) return Tone::On;
    if (off) return Tone::Off;

    const size_t added = newLogLines(before.log, after.log);
    for (size_t i = after.log.size() - added; i < after.log.size(); ++i) {
        const std::string& line = after.log[i];
        if (line.size() <= kLogStamp) continue;
        for (const CheatState& c : after.cheats) {
            if (c.lastError.empty() || c.lastError.rfind("freeze:", 0) == 0) continue;
            if (line.compare(kLogStamp, std::string::npos, c.id + ": " + c.lastError) == 0) return Tone::Fail;
        }
    }
    return Tone::None;
}

std::vector<int16_t> toneSamples(Tone tone)
{
    std::vector<int16_t> s;
    switch (tone) {
    case Tone::None: break;
    case Tone::On:   // two notes, rising
        addNote(s, {587.33, 70.0});
        addNote(s, {880.00, 110.0});
        break;
    case Tone::Off:  // the same two, falling
        addNote(s, {880.00, 70.0});
        addNote(s, {587.33, 110.0});
        break;
    case Tone::Fail: // one low note
        addNote(s, {293.66, 180.0});
        break;
    }
    return s;
}

std::vector<uint8_t> toneWav(Tone tone)
{
    const std::vector<int16_t> samples = toneSamples(tone);
    std::vector<uint8_t> b;
    if (samples.empty()) return b;
    const uint32_t dataBytes = static_cast<uint32_t>(samples.size() * 2);
    b.reserve(44 + dataBytes);
    putTag(b, "RIFF");
    put32(b, 36 + dataBytes);
    putTag(b, "WAVE");
    putTag(b, "fmt ");
    put32(b, 16);              // PCM format block
    put16(b, 1);               // PCM
    put16(b, 1);               // mono
    put32(b, kToneRate);
    put32(b, kToneRate * 2);   // bytes per second
    put16(b, 2);               // bytes per sample frame
    put16(b, 16);              // bits per sample
    putTag(b, "data");
    put32(b, dataBytes);
    for (const int16_t v : samples) put16(b, static_cast<uint16_t>(v));
    return b;
}

}  // namespace paradox::app
