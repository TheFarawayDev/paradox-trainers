// JSON parser tests.
#include "paradox/json.h"
#include "test_framework.h"

using namespace paradox;

namespace {
json::Value ok(const std::string& text)
{
    json::Value v;
    json::Error e;
    const bool good = json::parse(text, v, e);
    CHECK_MSG(good, "parse failed: " + e.str() + " for " + text);
    return v;
}

json::Error bad(const std::string& text)
{
    json::Value v;
    json::Error e;
    const bool good = json::parse(text, v, e);
    CHECK_MSG(!good, "parsed, expected an error: " + text);
    return e;
}
}  // namespace

TEST(json_values)
{
    const json::Value v = ok(R"( {"a": [1, -2, 3.5, true, false, null, "x"], "b": {}, "c": []} )");
    REQUIRE(v.isObject());
    CHECK_EQ(v.members().size(), size_t{3});
    CHECK_EQ(v.members()[0].first, std::string("a"));   // key order kept
    const json::Value& a = *v.find("a");
    REQUIRE(a.isArray() && a.items().size() == 7);
    CHECK(a.items()[0].isIntegerLiteral() && a.items()[0].asInt64() == 1);
    CHECK(a.items()[1].asInt64() == -2);
    CHECK(a.items()[2].numKind() == json::NumKind::Double && a.items()[2].asDouble() == 3.5);
    CHECK(a.items()[3].isBool() && a.items()[3].asBool());
    CHECK(a.items()[4].isBool() && !a.items()[4].asBool());
    CHECK(a.items()[5].isNull());
    CHECK(a.items()[6].isString() && a.items()[6].asString() == "x");
    CHECK(v.find("b")->isObject() && v.find("b")->size() == 0);
    CHECK(v.find("c")->isArray() && v.find("c")->size() == 0);
    CHECK(v.find("missing") == nullptr);
}

TEST(json_numbers_keep_kind_and_text)
{
    const json::Value v = ok("[1000000000000000, 1e15, 9223372036854775807, 9223372036854775808, "
                             "18446744073709551615, 18446744073709551616, -9223372036854775808, 1.0, -0, 0.5e-3, 1E400]");
    const auto& it = v.items();
    CHECK(it[0].numKind() == json::NumKind::Int && it[0].asInt64() == 1000000000000000LL);
    CHECK_EQ(it[0].numberText(), std::string("1000000000000000"));
    CHECK(it[1].numKind() == json::NumKind::Double && it[1].asDouble() == 1e15);
    CHECK_EQ(it[1].numberDisplay(), std::string("1e15"));
    CHECK(it[2].numKind() == json::NumKind::Int && it[2].asInt64() == INT64_MAX);
    CHECK(it[3].numKind() == json::NumKind::UInt && it[3].asUInt64() == 9223372036854775808ull);
    CHECK(it[4].numKind() == json::NumKind::UInt && it[4].asUInt64() == UINT64_MAX);
    CHECK(it[5].numKind() == json::NumKind::BigInt && it[5].isIntegral());
    CHECK(it[6].numKind() == json::NumKind::Int && it[6].asInt64() == INT64_MIN);
    CHECK(it[7].numKind() == json::NumKind::Double && it[7].isIntegral());
    CHECK(it[8].numKind() == json::NumKind::Int && it[8].asInt64() == 0);
    CHECK(it[9].asDouble() == 0.0005);
    CHECK(!it[10].isFinite());   // overflows to inf, like Python's float()
    // round trip of the text
    CHECK_EQ(ok("{\"max\": 1000000000000000}").dump(), std::string("{\"max\": 1000000000000000}"));
}

TEST(json_strings_and_escapes)
{
    const json::Value v = ok(R"(["a\"b\\c\/d\b\f\n\r\t", "\u0041\u00e9\u20AC", "\ud83d\ude00", "caf)" "\xC3\xA9" R"("])");
    CHECK_EQ(v.items()[0].asString(), std::string("a\"b\\c/d\b\f\n\r\t"));
    CHECK_EQ(v.items()[1].asString(), std::string("A\xC3\xA9\xE2\x82\xAC"));
    CHECK_EQ(v.items()[2].asString(), std::string("\xF0\x9F\x98\x80"));
    CHECK_EQ(v.items()[3].asString(), std::string("caf\xC3\xA9"));
    CHECK_EQ(json::quote("a\"\n\xC3\xA9"), std::string("\"a\\\"\\n\\u00e9\""));
}

TEST(json_bom_is_skipped)
{
    const json::Value v = ok("\xEF\xBB\xBF{\"a\": 1}");
    CHECK(v.find("a") != nullptr);
}

TEST(json_errors_with_position)
{
    json::Error e = bad("{\n  \"a\": 1,\n  \"a\": 2\n}");
    CHECK_EQ(e.message, std::string("duplicate key \"a\" in a JSON object"));
    CHECK_EQ(e.line, 3);
    CHECK_EQ(e.column, 3);
    e = bad("{\"a\": 1,}");
    CHECK_EQ(e.line, 1);
    CHECK_EQ(e.column, 9);
    e = bad("[1, 2");
    CHECK(e.message.find("end of the text") != std::string::npos);
    e = bad("[01]");
    CHECK(e.message.find("leading zeros") != std::string::npos);
    e = bad("[NaN]");
    CHECK(e.message.find("NaN") != std::string::npos);
    e = bad("[-Infinity]");
    CHECK(e.message.find("Infinity") != std::string::npos);
    e = bad("[\"tab\there\"]");
    CHECK(e.message.find("control character") != std::string::npos);
    e = bad("[\"\\x\"]");
    CHECK(e.message.find("bad escape") != std::string::npos);
    e = bad("[\"\\ud800\"]");
    CHECK(e.message.find("surrogate") != std::string::npos);
    e = bad("[\"\xFF\"]");
    CHECK(e.message.find("UTF-8") != std::string::npos);
    e = bad("{\"a\" 1}");
    CHECK(e.message.find("':'") != std::string::npos);
    e = bad("[1] x");
    CHECK(e.message.find("extra data") != std::string::npos);
    e = bad("");
    CHECK(e.line == 1 && e.column == 1);
    e = bad("[tru]");
    CHECK(e.message.find("expected a value") != std::string::npos);
    e = bad("{'a': 1}");
    CHECK(e.message.find("double quotes") != std::string::npos);
    e = bad("[1.]");
    CHECK(e.message.find("digit") != std::string::npos);
    // columns count characters, not bytes
    e = bad("[\"\xC3\xA9\", x]");
    CHECK_EQ(e.column, 7);
    CHECK_EQ(e.str(), e.message + " (line 1, column 7)");
}

TEST(json_deep_nesting_is_rejected)
{
    std::string deep(300, '[');
    deep += std::string(300, ']');
    const json::Error e = bad(deep);
    CHECK(e.message.find("too deep") != std::string::npos);
}
