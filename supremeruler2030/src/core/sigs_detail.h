// Internal entry points of sigs.cpp, exposed for tools/tests (not for game modules).
#pragma once
#include <cstdint>
#include <string>

namespace sc::sigs::detail {

// Runs the resolve DSL documented in core.h starting at 'match'.
//   base      module base used by the 'rva' step
//   manualRva value of the sig's 'rva' key (0 = none; the 'rva' step fails without it)
//   isValue   kind=value: exactly one i8/u8/i16/u16/i32/u32 step is required and must be last;
//             signed reads are sign-extended to 64 bits. kind=address: no width steps allowed,
//             a zero result is an error.
// Memory is read through mem::ReadBytes, so bad pointers yield false + err instead of a crash.
bool ResolveAt(const std::string& resolve, uintptr_t match, uintptr_t base, uint64_t manualRva, bool isValue,
               uint64_t& out, std::string& err);

} // namespace sc::sigs::detail
