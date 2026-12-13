// Internal helpers of the engine (not part of the public API).
#pragma once
#include <cstdint>
#include <string>
#include <string_view>

namespace paradox::detail {

// repr() of a Python str for ASCII text: 'abc', "it's", control characters escaped. Used so that
// messages match Paradox RE word for word.
std::string pyRepr(std::string_view s);

std::string lower(std::string_view s);
bool iequals(std::string_view a, std::string_view b);
bool startsWith(std::string_view s, std::string_view prefix);
bool endsWithI(std::string_view s, std::string_view suffix);

// C locale isspace(): space, \t \n \v \f \r.
inline bool isCSpace(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
// Python str.isspace() for ASCII: the C set plus \x1c..\x1f.
inline bool isPySpace(char c) { return isCSpace(c) || (c >= '\x1c' && c <= '\x1f'); }
std::string_view trimC(std::string_view s);

std::string hex(uint64_t v);                  // "0x1F" (upper case)
std::string format(const char* fmt, ...);     // printf into a std::string

std::wstring widen(std::string_view utf8);
std::string narrow(std::wstring_view wide);

}  // namespace paradox::detail
