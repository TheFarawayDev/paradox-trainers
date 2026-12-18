// Paradox engine: loading a trainer's own DLL into a game (in-game trainers, and the in-game helpers
// of cheat files, docs/platform/CHEAT_FILE.md "In-game helpers").
//
// Windows' own loader does the work: a thread in the game calls LoadLibraryW with the path. Only ever
// used with DLLs that ship with Paradox, next to the trainer they belong to.
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>

namespace paradox {

// "" when the file is a 64-bit or 32-bit Windows DLL, else why it cannot be used ("it is not there").
// loadPlugin also checks that it is built for the same kind of process as the game.
std::string checkPluginFile(const std::filesystem::path& dll);

// Whether a module with this file name is in the process: 1 yes, 0 no, -1 the list cannot be read.
int pluginLoaded(uint32_t pid, const std::wstring& fileName);

// Loads the DLL and waits until its DllMain is done. Returns "" or the error; 'hint' gets advice for
// the player when there is some.
std::string loadPlugin(uint32_t pid, const std::filesystem::path& dll, std::string& hint);

// How long ago the process started, in milliseconds (0 when that cannot be read).
uint64_t processAgeMs(uint32_t pid);

}  // namespace paradox
