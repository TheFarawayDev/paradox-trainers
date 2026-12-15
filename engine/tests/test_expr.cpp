// Address expressions against the shared file engine/tests/data/expressions.json (also run by
// tools/paradox-re/tests/test_shared_expressions.py against the Python evaluator).
#include <cstring>
#include <map>

#include "paradox/expr.h"
#include "paradox/json.h"
#include "test_framework.h"

using namespace paradox;

namespace {

uint64_t num(const std::string& text)
{
    std::string t = text;
    bool neg = false;
    if (!t.empty() && t[0] == '-') { neg = true; t = t.substr(1); }
    uint64_t v = 0;
    if (t.size() > 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) v = std::stoull(t.substr(2), nullptr, 16);
    else v = std::stoull(t, nullptr, 10);
    return neg ? 0 - v : v;
}

std::string lower(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

struct FakeWorld {
    std::map<std::string, uint64_t> sigs, mods;
    std::map<uint64_t, uint8_t> mem;
    std::map<std::string, ValueResolver::Def> defs;

    explicit FakeWorld(const json::Value& env)
    {
        for (const auto& [k, v] : env.find("signatures")->members()) sigs[lower(k)] = num(v.asString());
        for (const auto& [k, v] : env.find("modules")->members()) mods[lower(k)] = num(v.asString());
        for (const json::Value& m : env.find("memory")->items()) {
            const uint64_t at = num(m.find("address")->asString());
            std::vector<uint8_t> data;
            if (const json::Value* u = m.find("u64")) {
                const uint64_t x = num(u->asString());
                for (int i = 0; i < 8; ++i) data.push_back(static_cast<uint8_t>(x >> (8 * i)));
            } else {
                const std::string& hex = m.find("bytes")->asString();
                for (size_t i = 0; i + 1 < hex.size(); i += 3) data.push_back(static_cast<uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
            }
            for (size_t i = 0; i < data.size(); ++i) mem[at + i] = data[i];
        }
        for (const auto& [name, v] : env.find("values")->members()) {
            ValueResolver::Def d;
            d.type = *parseValueType(v.find("type")->asString());
            try {
                d.expr = Expr::parse(v.find("address")->asString());
            } catch (const ExprError&) {
                // left empty: evaluating it fails, like Paradox RE parsing it lazily
            }
            defs[name] = d;
        }
    }

    ValueResolver resolver()
    {
        return ValueResolver(
            &defs,
            [this](const std::string& n) {
                auto it = sigs.find(lower(n));
                if (it == sigs.end()) throw ExprError("signature " + n + " is not in the sigs.ini file");
                return it->second;
            },
            [this](const std::string& n) {
                auto it = mods.find(lower(n));
                if (it == mods.end()) throw ExprError("module " + n + " is not loaded");
                return it->second;
            },
            [this](uint64_t a, void* out, size_t n) {
                auto* o = static_cast<uint8_t*>(out);
                for (size_t i = 0; i < n; ++i) {
                    auto it = mem.find(a + i);
                    if (it == mem.end()) return false;
                    o[i] = it->second;
                }
                return true;
            });
    }
};

}  // namespace

TEST(expr_shared_file)
{
    json::Value doc;
    json::Error err;
    REQUIRE(json::parse(test::readText(test::testData() / "expressions.json"), doc, err));
    const json::Value& env = *doc.find("environment");
    int results = 0, parseErrors = 0, evalErrors = 0;
    for (const json::Value& c : doc.find("cases")->items()) {
        const std::string expr = c.find("expr")->asString();
        FakeWorld world(env);
        ValueResolver res = world.resolver();
        if (const json::Value* r = c.find("result")) {
            try {
                const uint64_t got = Expr::parse(expr).evaluate(res);
                CHECK_MSG(got == num(r->asString()), "expr " + expr + ": got " + hexAddr(got) + ", expected " + r->asString());
            } catch (const ExprError& e) {
                CHECK_MSG(false, "expr " + expr + ": unexpected error " + e.what());
            }
            ++results;
        } else if (c.find("error")->asString() == "parse") {
            try {
                Expr::parse(expr);
                CHECK_MSG(false, "expr " + expr + ": parsed, expected a syntax error");
            } catch (const ExprError& e) {
                CHECK_MSG(std::string(e.what()) == c.find("message")->asString(),
                          "expr " + expr + ": message '" + e.what() + "', expected '" + c.find("message")->asString() + "'");
            }
            ++parseErrors;
        } else {
            Expr e;
            try {
                e = Expr::parse(expr);
            } catch (const ExprError& ex) {
                CHECK_MSG(false, "expr " + expr + ": unexpected syntax error " + ex.what());
                continue;
            }
            bool threw = false;
            try {
                e.evaluate(res);
            } catch (const ExprError&) {
                threw = true;
            }
            CHECK_MSG(threw, "expr " + expr + ": evaluated, expected an error");
            ++evalErrors;
        }
    }
    CHECK(results > 30);
    CHECK(parseErrors > 20);
    CHECK(evalErrors > 5);
}

TEST(expr_names_in_order)
{
    const Expr e = Expr::parse("[[g_game] + game_off_world] + ${player_index} * country_size + game.exe + g_game");
    CHECK(e.signatures() == (std::vector<std::string>{"g_game", "game_off_world", "country_size"}));
    CHECK(e.refs() == (std::vector<std::string>{"player_index"}));
    CHECK(e.modules() == (std::vector<std::string>{"game.exe"}));
}

TEST(expr_cycle_message)
{
    std::map<std::string, ValueResolver::Def> defs;
    defs["a"] = {ValueType::I32, Expr::parse("${b}")};
    defs["b"] = {ValueType::I32, Expr::parse("${a}")};
    ValueResolver r(&defs, [](const std::string&) -> uint64_t { throw ExprError("no"); },
                    [](const std::string&) -> uint64_t { throw ExprError("no"); },
                    [](uint64_t, void*, size_t) { return false; });
    try {
        r.address("a");
        CHECK(false);
    } catch (const ExprError& e) {
        CHECK_EQ(std::string(e.what()), std::string("${} cycle: a -> b -> a"));
    }
}

// A Unity IL2CPP metadata global holds a small odd number until the game fills it in. The address
// that number gives may be mapped, so the chain must stop at the global itself: no address, no
// read, and so nothing a freeze could write to.
TEST(expr_odd_pointer_is_not_followed)
{
    std::map<uint64_t, uint64_t> q;            // 8-byte cells of a little world
    const uint64_t global = 0x7FF600001000ull;
    const uint64_t token = 0xC003E291ull;      // what the global holds before first use
    const uint64_t object = 0x1D000002000ull;
    q[global] = token;
    q[token + 0x20] = object;                  // by chance readable: this is the case to stop
    q[object + 0x10] = 0x3F800000ull;
    std::map<std::string, ValueResolver::Def> defs;
    defs["v"] = {ValueType::F32, Expr::parse("[[g]+0x20]+0x10")};
    int reads = 0;
    auto make = [&] {
        return ValueResolver(&defs, [&](const std::string&) { return global; },
                             [](const std::string&) -> uint64_t { throw ExprError("no"); },
                             [&](uint64_t a, void* out, size_t n) {
                                 ++reads;
                                 auto it = q.find(a);
                                 if (it == q.end() || n > 8) return false;
                                 std::memcpy(out, &it->second, n);
                                 return true;
                             });
    };
    for (int pass = 0; pass < 2; ++pass) {
        ValueResolver r = make();
        reads = 0;
        try {
            if (pass == 0) r.address("v"); else r.read("v");
            CHECK(false);
        } catch (const ExprError& e) {
            CHECK(std::string(e.what()).find("is not set yet") != std::string::npos);
        }
        CHECK_EQ(reads, 1);                    // the global, and nothing behind the number in it
    }
    q[global] = 0x1D000004000ull;              // the game has filled the global in
    q[0x1D000004000ull + 0x20] = object;
    ValueResolver r = make();
    CHECK_EQ(r.address("v"), object + 0x10);
    CHECK(r.read("v").toDouble() == 1.0);
}
