// Value types: encode/decode and clamping.
#include <cmath>
#include <cstring>

#include "paradox/types.h"
#include "test_framework.h"

using namespace paradox;

namespace {
std::vector<uint8_t> enc(ValueType t, const Scalar& v, Scalar* stored = nullptr)
{
    uint8_t b[8] = {};
    const Scalar s = encodeValue(t, v, b);
    if (stored) *stored = s;
    return std::vector<uint8_t>(b, b + typeSize(t));
}
}  // namespace

TEST(types_names_and_sizes)
{
    const char* names[] = {"i8", "u8", "i16", "u16", "i32", "u32", "i64", "u64", "f32", "f64", "bool"};
    const size_t sizes[] = {1, 1, 2, 2, 4, 4, 8, 8, 4, 8, 1};
    for (size_t i = 0; i < 11; ++i) {
        const auto t = parseValueType(names[i]);
        REQUIRE(t.has_value());
        CHECK_EQ(std::string(typeName(*t)), std::string(names[i]));
        CHECK_EQ(typeSize(*t), sizes[i]);
    }
    CHECK(!parseValueType("int").has_value());
    CHECK(!parseValueType("I32").has_value());
    CHECK(isFloatType(ValueType::F32) && !isFloatType(ValueType::Bool));
}

TEST(types_round_trip_every_type)
{
    struct Case {
        ValueType t;
        Scalar v;
        std::vector<uint8_t> bytes;
    };
    const Case cases[] = {
        {ValueType::I8, Scalar::fromInt(-5), {0xFB}},
        {ValueType::U8, Scalar::fromUInt(0xC2), {0xC2}},
        {ValueType::I16, Scalar::fromInt(-2), {0xFE, 0xFF}},
        {ValueType::U16, Scalar::fromUInt(321), {0x41, 0x01}},
        {ValueType::I32, Scalar::fromInt(-123456), {0xC0, 0x1D, 0xFE, 0xFF}},
        {ValueType::U32, Scalar::fromUInt(0xDEADBEEF), {0xEF, 0xBE, 0xAD, 0xDE}},
        {ValueType::I64, Scalar::fromInt(9000000001LL), {0x01, 0x1A, 0x71, 0x18, 0x02, 0, 0, 0}},
        {ValueType::U64, Scalar::fromUInt(UINT64_MAX), {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}},
        {ValueType::F32, Scalar::fromFloat(1.0), {0x00, 0x00, 0x80, 0x3F}},
        {ValueType::F64, Scalar::fromFloat(12345.5), {0, 0, 0, 0, 0xC0, 0x1C, 0xC8, 0x40}},
        {ValueType::Bool, Scalar::fromUInt(1), {0x01}},
    };
    for (const Case& c : cases) {
        CHECK_MSG(enc(c.t, c.v) == c.bytes, std::string("encode ") + typeName(c.t));
        const Scalar back = decodeValue(c.t, c.bytes.data());
        CHECK_MSG(back == c.v, std::string("decode ") + typeName(c.t));
    }
}

TEST(types_clamp_and_round)
{
    Scalar s;
    enc(ValueType::U8, Scalar::fromInt(300), &s);
    CHECK(s == Scalar::fromUInt(255));
    enc(ValueType::U8, Scalar::fromInt(-1), &s);
    CHECK(s == Scalar::fromUInt(0));
    enc(ValueType::I8, Scalar::fromFloat(-1000.0), &s);
    CHECK(s == Scalar::fromInt(-128));
    enc(ValueType::I32, Scalar::fromFloat(2.5), &s);
    CHECK(s == Scalar::fromInt(3));   // rounds half away from zero
    enc(ValueType::I32, Scalar::fromFloat(-2.5), &s);
    CHECK(s == Scalar::fromInt(-3));
    enc(ValueType::I64, Scalar::fromFloat(1e30), &s);
    CHECK(s == Scalar::fromInt(INT64_MAX));
    enc(ValueType::U64, Scalar::fromFloat(-5.0), &s);
    CHECK(s == Scalar::fromUInt(0));
    enc(ValueType::I64, Scalar::fromUInt(UINT64_MAX), &s);
    CHECK(s == Scalar::fromInt(INT64_MAX));
    enc(ValueType::Bool, Scalar::fromFloat(0.25), &s);
    CHECK(s == Scalar::fromUInt(1));
    enc(ValueType::Bool, Scalar::fromInt(0), &s);
    CHECK(s == Scalar::fromUInt(0));
    enc(ValueType::F32, Scalar::fromFloat(1e300), &s);
    CHECK(s.toDouble() == static_cast<double>(3.4028234663852886e38f));
    enc(ValueType::I32, Scalar::fromFloat(std::nan("")), &s);
    CHECK(s == Scalar::fromInt(0));
    enc(ValueType::I64, Scalar::fromInt(-9000000000000000000LL), &s);
    CHECK(s == Scalar::fromInt(-9000000000000000000LL));   // exact, no double rounding
}

TEST(types_format)
{
    CHECK_EQ(formatScalar(ValueType::F32, Scalar::fromFloat(static_cast<double>(87.5f))), std::string("87.5"));
    CHECK_EQ(formatScalar(ValueType::F32, Scalar::fromFloat(static_cast<double>(0.1f))), std::string("0.1"));
    CHECK_EQ(formatScalar(ValueType::F64, Scalar::fromFloat(0.1)), std::string("0.1"));
    CHECK_EQ(formatScalar(ValueType::F64, Scalar::fromFloat(12345.5)), std::string("12345.5"));
    CHECK_EQ(formatScalar(ValueType::I8, Scalar::fromInt(-5)), std::string("-5"));
    CHECK_EQ(formatScalar(ValueType::U64, Scalar::fromUInt(UINT64_MAX)), std::string("18446744073709551615"));
    CHECK(Scalar::fromInt(5) == Scalar::fromUInt(5));
    CHECK(!(Scalar::fromInt(-1) == Scalar::fromUInt(UINT64_MAX)));
    CHECK_EQ(Scalar::fromInt(-1).toBits64(), UINT64_MAX);
}
