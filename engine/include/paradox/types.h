// Paradox engine: value types of the cheat file format ("values": i8 u8 i16 u16 i32 u32 i64 u64
// f32 f64 bool) and conversion between numbers and their little-endian bytes in game memory.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace paradox {

enum class ValueType : uint8_t { I8, U8, I16, U16, I32, U32, I64, U64, F32, F64, Bool };

const char* typeName(ValueType t);                          // "i32"
std::optional<ValueType> parseValueType(std::string_view s);  // "i32" -> I32 (exact, lower case)
size_t typeSize(ValueType t);                               // bytes in memory (bool = 1)
bool isFloatType(ValueType t);                              // f32, f64
bool isSignedType(ValueType t);                             // i8..i64 (and the floats)
// Integer limits of a type as doubles (floats: -max..max, bool: 0..1).
double typeMin(ValueType t);
double typeMax(ValueType t);

// A number read from or written to game memory. Integer types keep exact 64-bit values.
struct Scalar {
    enum class Kind : uint8_t { Int, UInt, Float };
    Kind kind = Kind::Int;
    int64_t i = 0;      // Kind::Int
    uint64_t u = 0;     // Kind::UInt
    double f = 0;       // Kind::Float

    static Scalar fromInt(int64_t v) { Scalar s; s.kind = Kind::Int; s.i = v; return s; }
    static Scalar fromUInt(uint64_t v) { Scalar s; s.kind = Kind::UInt; s.u = v; return s; }
    static Scalar fromFloat(double v) { Scalar s; s.kind = Kind::Float; s.f = v; return s; }

    double toDouble() const;
    // Integer value with 64-bit wraparound (floats are truncated toward zero, saturated).
    uint64_t toBits64() const;
    bool operator==(const Scalar& o) const;
};

// Maximum number of bytes of any value type.
constexpr size_t kMaxValueBytes = 8;
using ValueBytes = std::array<uint8_t, kMaxValueBytes>;

// Decodes typeSize(t) little-endian bytes: signed types sign-extend into Kind::Int, unsigned types
// and bool into Kind::UInt, f32/f64 into Kind::Float.
Scalar decodeValue(ValueType t, const uint8_t* bytes);

// Converts a number to the type, clamping to the type's range (saturating, never wrapping):
// floats round to the nearest integer for integer types, NaN becomes 0, bool is 0 or 1 (any
// non-zero number is 1). Returns the stored value (what decodeValue gives back) and fills 'out'.
Scalar encodeValue(ValueType t, const Scalar& v, uint8_t* out);
Scalar encodeValue(ValueType t, double v, uint8_t* out);
Scalar encodeValue(ValueType t, int64_t v, uint8_t* out);

// Clamps a number to the type's range and representable values (same rules as encodeValue).
Scalar clampToType(ValueType t, const Scalar& v);

// Formats a value for display: integers in decimal, f32 with up to 9 significant digits, f64 with
// up to 17 (shortest text that round-trips).
std::string formatScalar(ValueType t, const Scalar& v);

}  // namespace paradox
