// Value types: see paradox/types.h.
#include "paradox/types.h"

#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace paradox {

namespace {
constexpr double kTwo63 = 9223372036854775808.0;
constexpr double kTwo64 = 18446744073709551616.0;

struct IntRange {
    bool isSigned;
    int64_t smin, smax;   // signed types
    uint64_t umax;        // unsigned types
};

IntRange rangeOf(ValueType t)
{
    switch (t) {
    case ValueType::I8: return {true, INT8_MIN, INT8_MAX, 0};
    case ValueType::I16: return {true, INT16_MIN, INT16_MAX, 0};
    case ValueType::I32: return {true, INT32_MIN, INT32_MAX, 0};
    case ValueType::I64: return {true, INT64_MIN, INT64_MAX, 0};
    case ValueType::U8: return {false, 0, 0, UINT8_MAX};
    case ValueType::U16: return {false, 0, 0, UINT16_MAX};
    case ValueType::U32: return {false, 0, 0, UINT32_MAX};
    case ValueType::U64: return {false, 0, 0, UINT64_MAX};
    case ValueType::Bool: return {false, 0, 0, 1};
    default: return {true, 0, 0, 0};
    }
}
}  // namespace

const char* typeName(ValueType t)
{
    switch (t) {
    case ValueType::I8: return "i8";
    case ValueType::U8: return "u8";
    case ValueType::I16: return "i16";
    case ValueType::U16: return "u16";
    case ValueType::I32: return "i32";
    case ValueType::U32: return "u32";
    case ValueType::I64: return "i64";
    case ValueType::U64: return "u64";
    case ValueType::F32: return "f32";
    case ValueType::F64: return "f64";
    case ValueType::Bool: return "bool";
    }
    return "?";
}

std::optional<ValueType> parseValueType(std::string_view s)
{
    static constexpr ValueType all[] = {ValueType::I8, ValueType::U8, ValueType::I16, ValueType::U16,
                                        ValueType::I32, ValueType::U32, ValueType::I64, ValueType::U64,
                                        ValueType::F32, ValueType::F64, ValueType::Bool};
    for (ValueType t : all)
        if (s == typeName(t)) return t;
    return std::nullopt;
}

size_t typeSize(ValueType t)
{
    switch (t) {
    case ValueType::I8: case ValueType::U8: case ValueType::Bool: return 1;
    case ValueType::I16: case ValueType::U16: return 2;
    case ValueType::I32: case ValueType::U32: case ValueType::F32: return 4;
    default: return 8;
    }
}

bool isFloatType(ValueType t) { return t == ValueType::F32 || t == ValueType::F64; }

bool isSignedType(ValueType t)
{
    return t == ValueType::I8 || t == ValueType::I16 || t == ValueType::I32 || t == ValueType::I64 || isFloatType(t);
}

double typeMin(ValueType t)
{
    if (t == ValueType::F32) return -static_cast<double>(FLT_MAX);
    if (t == ValueType::F64) return -DBL_MAX;
    const IntRange r = rangeOf(t);
    return r.isSigned ? static_cast<double>(r.smin) : 0.0;
}

double typeMax(ValueType t)
{
    if (t == ValueType::F32) return static_cast<double>(FLT_MAX);
    if (t == ValueType::F64) return DBL_MAX;
    const IntRange r = rangeOf(t);
    return r.isSigned ? static_cast<double>(r.smax) : static_cast<double>(r.umax);
}

double Scalar::toDouble() const
{
    switch (kind) {
    case Kind::Int: return static_cast<double>(i);
    case Kind::UInt: return static_cast<double>(u);
    case Kind::Float: return f;
    }
    return 0;
}

uint64_t Scalar::toBits64() const
{
    switch (kind) {
    case Kind::Int: return static_cast<uint64_t>(i);
    case Kind::UInt: return u;
    case Kind::Float: {
        if (std::isnan(f)) return 0;
        const double t = std::trunc(f);
        if (t >= kTwo63) return t >= kTwo64 ? UINT64_MAX : static_cast<uint64_t>(t);
        if (t < -kTwo63) return static_cast<uint64_t>(INT64_MIN);
        return static_cast<uint64_t>(static_cast<int64_t>(t));
    }
    }
    return 0;
}

bool Scalar::operator==(const Scalar& o) const
{
    if (kind == Kind::Float || o.kind == Kind::Float) return toDouble() == o.toDouble();
    if (kind == o.kind) return kind == Kind::Int ? i == o.i : u == o.u;
    // Int vs UInt
    const Scalar& s = kind == Kind::Int ? *this : o;
    const Scalar& un = kind == Kind::Int ? o : *this;
    return s.i >= 0 && static_cast<uint64_t>(s.i) == un.u;
}

Scalar decodeValue(ValueType t, const uint8_t* b)
{
    switch (t) {
    case ValueType::I8: { int8_t v; std::memcpy(&v, b, 1); return Scalar::fromInt(v); }
    case ValueType::U8: return Scalar::fromUInt(b[0]);
    case ValueType::Bool: return Scalar::fromUInt(b[0]);
    case ValueType::I16: { int16_t v; std::memcpy(&v, b, 2); return Scalar::fromInt(v); }
    case ValueType::U16: { uint16_t v; std::memcpy(&v, b, 2); return Scalar::fromUInt(v); }
    case ValueType::I32: { int32_t v; std::memcpy(&v, b, 4); return Scalar::fromInt(v); }
    case ValueType::U32: { uint32_t v; std::memcpy(&v, b, 4); return Scalar::fromUInt(v); }
    case ValueType::I64: { int64_t v; std::memcpy(&v, b, 8); return Scalar::fromInt(v); }
    case ValueType::U64: { uint64_t v; std::memcpy(&v, b, 8); return Scalar::fromUInt(v); }
    case ValueType::F32: { float v; std::memcpy(&v, b, 4); return Scalar::fromFloat(static_cast<double>(v)); }
    case ValueType::F64: { double v; std::memcpy(&v, b, 8); return Scalar::fromFloat(v); }
    }
    return {};
}

Scalar clampToType(ValueType t, const Scalar& v)
{
    if (t == ValueType::F64 || t == ValueType::F32) {
        double d = v.toDouble();
        if (std::isnan(d)) d = 0;
        const double mx = typeMax(t);
        if (d > mx) d = mx;
        if (d < -mx) d = -mx;
        if (t == ValueType::F32) d = static_cast<double>(static_cast<float>(d));
        return Scalar::fromFloat(d);
    }
    if (t == ValueType::Bool) {
        const bool nz = v.kind == Scalar::Kind::Float ? (v.f != 0 && !std::isnan(v.f))
                                                      : (v.kind == Scalar::Kind::Int ? v.i != 0 : v.u != 0);
        return Scalar::fromUInt(nz ? 1 : 0);
    }
    const IntRange r = rangeOf(t);
    if (r.isSigned) {
        int64_t x = 0;
        if (v.kind == Scalar::Kind::Int) x = v.i;
        else if (v.kind == Scalar::Kind::UInt) x = v.u > static_cast<uint64_t>(INT64_MAX) ? INT64_MAX : static_cast<int64_t>(v.u);
        else {
            const double d = std::isnan(v.f) ? 0.0 : std::round(v.f);
            if (d >= kTwo63) x = INT64_MAX;
            else if (d < -kTwo63) x = INT64_MIN;
            else x = static_cast<int64_t>(d);
        }
        if (x < r.smin) x = r.smin;
        if (x > r.smax) x = r.smax;
        return Scalar::fromInt(x);
    }
    uint64_t x = 0;
    if (v.kind == Scalar::Kind::Int) x = v.i < 0 ? 0 : static_cast<uint64_t>(v.i);
    else if (v.kind == Scalar::Kind::UInt) x = v.u;
    else {
        const double d = std::isnan(v.f) ? 0.0 : std::round(v.f);
        if (d <= 0) x = 0;
        else if (d >= kTwo64) x = UINT64_MAX;
        else x = static_cast<uint64_t>(d);
    }
    if (x > r.umax) x = r.umax;
    return Scalar::fromUInt(x);
}

Scalar encodeValue(ValueType t, const Scalar& v, uint8_t* out)
{
    const Scalar c = clampToType(t, v);
    std::memset(out, 0, typeSize(t));
    switch (t) {
    case ValueType::F32: { const float f = static_cast<float>(c.f); std::memcpy(out, &f, 4); break; }
    case ValueType::F64: std::memcpy(out, &c.f, 8); break;
    default: {
        const uint64_t bits = c.kind == Scalar::Kind::Int ? static_cast<uint64_t>(c.i) : c.u;
        std::memcpy(out, &bits, typeSize(t));   // little-endian: the low bytes
        break;
    }
    }
    return c;
}

Scalar encodeValue(ValueType t, double v, uint8_t* out) { return encodeValue(t, Scalar::fromFloat(v), out); }
Scalar encodeValue(ValueType t, int64_t v, uint8_t* out) { return encodeValue(t, Scalar::fromInt(v), out); }

std::string formatScalar(ValueType t, const Scalar& v)
{
    if (v.kind == Scalar::Kind::Int) return std::to_string(v.i);
    if (v.kind == Scalar::Kind::UInt) return std::to_string(v.u);
    if (std::isnan(v.f)) return "nan";
    if (std::isinf(v.f)) return v.f > 0 ? "inf" : "-inf";
    char buf[64];
    if (t == ValueType::F32) {
        const float f = static_cast<float>(v.f);
        for (int p = 1; p <= 9; ++p) {
            std::snprintf(buf, sizeof buf, "%.*g", p, static_cast<double>(f));
            if (std::strtof(buf, nullptr) == f) break;
        }
        return buf;
    }
    for (int p = 1; p <= 17; ++p) {
        std::snprintf(buf, sizeof buf, "%.*g", p, v.f);
        if (std::strtod(buf, nullptr) == v.f) break;
    }
    return buf;
}

}  // namespace paradox
