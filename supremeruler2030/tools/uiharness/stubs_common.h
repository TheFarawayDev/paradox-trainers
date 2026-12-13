// Shared fake-world helpers of the UI harness (defined in stubs.cpp), for the per-area stub files
// stubs_cheats.cpp, stubs_country.cpp, stubs_diplomacy.cpp, stubs_units.cpp, stubs_map.cpp, stubs_tech.cpp.
// Everything is deterministic: the same inputs always render the same page.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace harness::fake {

bool     Host();                                              // harness runs as multiplayer host
uint32_t Hash(uint32_t a, uint32_t b = 0, uint32_t c = 0);    // stable integer hash
double   Unit01(uint32_t a, uint32_t b = 0, uint32_t c = 0);  // stable value in [0, 1)
int      CountryCount();                                      // valid active region indices are 1..CountryCount()-1
bool     Active(int region);
std::string RecordEdit(const char* fmt, ...);                 // logs a requested edit, returns the text

inline constexpr int kMapW = 720, kMapH = 340;                // fake primary map size
inline constexpr int kPlayer = 1;                             // local player's region
inline constexpr int kSelected = 21;                          // region selected in the game UI

// Fake designs (ids are sparse). branch: 0 land, 1 air, 2 naval; facility designs last.
struct FakeDesign { int id; const char* name; bool facility; float maxStr; uint8_t branch; uint8_t cls; };
const std::vector<FakeDesign>& DesignList();

} // namespace harness::fake
