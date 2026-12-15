// Cheat file loader and validator.
//   - the test target's trainer.json (tools/paradox-re/tests/data/target) loads with 0 problems
//   - engine/tests/data/cheatfile_cases.json: a rich base file and ~120 edits of it, each with the
//     exact problems Paradox RE's validate() reports (same "where" paths and messages)
//   - engine/tests/data/bad/*.json: whole broken files through the loader
#include "paradox/cheatfile.h"
#include "paradox/hotkeys.h"
#include "test_framework.h"

using namespace paradox;

namespace {

json::Value parseOrFail(const std::string& text)
{
    json::Value v;
    json::Error e;
    if (!json::parse(text, v, e)) test::fail(__FILE__, __LINE__, "bad JSON in a test case: " + e.str() + ": " + text);
    return v;
}

json::Value* step(json::Value& obj, const json::Value& seg)
{
    if (seg.isNumber()) {
        const size_t i = static_cast<size_t>(seg.asInt64());
        return obj.isArray() && i < obj.items().size() ? &obj.items()[i] : nullptr;
    }
    const std::string& key = seg.asString();
    if (key.rfind("id=", 0) == 0 && obj.isArray()) {
        for (json::Value& item : obj.items()) {
            const json::Value* id = item.isObject() ? item.find("id") : nullptr;
            if (id && id->isString() && id->asString() == key.substr(3)) return &item;
        }
        return nullptr;
    }
    for (auto& [k, v] : obj.members())
        if (k == key) return &v;
    return nullptr;
}

bool applyEdit(json::Value& doc, const json::Value& edit)
{
    const std::string op = edit.find("op")->asString();
    if (op == "replace_doc") {
        doc = *edit.find("value");
        return true;
    }
    const auto& path = edit.find("path")->items();
    const bool appending = op == "append" || op == "append_raw";
    json::Value* obj = &doc;
    const size_t walk = appending ? path.size() : path.size() - 1;
    for (size_t i = 0; i < walk; ++i) {
        obj = step(*obj, path[i]);
        if (!obj) return false;
    }
    if (appending) {
        obj->push(op == "append" ? *edit.find("value") : parseOrFail(edit.find("text")->asString()));
        return true;
    }
    const json::Value& last = path.back();
    if (op == "remove") {
        if (last.isNumber()) {
            obj->items().erase(obj->items().begin() + static_cast<ptrdiff_t>(last.asInt64()));
            return true;
        }
        auto& m = obj->members();
        for (auto it = m.begin(); it != m.end(); ++it)
            if (it->first == last.asString()) {
                m.erase(it);
                return true;
            }
        return false;
    }
    json::Value v = op == "set" ? *edit.find("value") : parseOrFail(edit.find("text")->asString());
    if (obj->isObject() && last.isString()) {
        obj->set(last.asString(), std::move(v));
        return true;
    }
    json::Value* target = step(*obj, last);
    if (!target) return false;
    *target = std::move(v);
    return true;
}

std::vector<std::string> strs(const std::vector<Problem>& ps)
{
    std::vector<std::string> out;
    for (const Problem& p : ps) out.push_back(p.str());
    return out;
}

std::string joinLines(const std::vector<std::string>& v)
{
    std::string s;
    for (const std::string& x : v) s += "\n        " + x;
    return s.empty() ? "\n        (none)" : s;
}

}  // namespace

TEST(cheatfile_target_loads_clean)
{
    const LoadResult r = loadCheatFile(test::repoRoot() / "tools/paradox-re/tests/data/target/trainer.json");
    CHECK_MSG(r.problems.empty(), joinLines(strs(r.problems)));
    CHECK(r.ok());
    const CheatFile& f = r.file;
    CHECK_EQ(f.game.process, std::string("target.exe"));
    CHECK_EQ(f.moduleName(), std::string("target.exe"));
    CHECK_EQ(f.values.size(), size_t{5});
    CHECK_EQ(f.categories.size(), size_t{2});
    CHECK_EQ(f.cheats.size(), size_t{9});
    CHECK_EQ(f.sigs.entries.size(), size_t{12});
    const ValueDef* gold = f.findValue("gold");
    REQUIRE(gold);
    CHECK(gold->type == ValueType::I32);
    CHECK(gold->expr.signatures().size() == 4);
    const Cheat* c = f.findCheat("treasury");
    REQUIRE(c);
    CHECK(c->control == Control::Number && c->action == Action::Set);
    CHECK(c->hotkey.empty() || isHotkeyText(c->hotkey));
}

TEST(cheatfile_standard_categories)
{
    const auto& cats = standardCategories();
    const std::vector<std::pair<std::string, std::string>> want = {
        {"player", "Player"},         {"money", "Money and resources"}, {"items", "Items and equipment"},
        {"units", "Units and vehicles"}, {"world", "World"},            {"game", "Game"},
    };
    REQUIRE(cats.size() == want.size());
    for (size_t i = 0; i < want.size(); ++i) {
        CHECK_EQ(std::string(cats[i].id), want[i].first);
        CHECK_EQ(std::string(cats[i].name), want[i].second);
        CHECK_EQ(standardCategoryIndex(want[i].first), static_cast<int>(i));
    }
    CHECK_EQ(standardCategoryIndex("economy"), -1);
    CHECK_EQ(standardCategoryIndex("Player"), -1);
    CHECK_EQ(standardCategoryIndex(""), -1);
}

TEST(cheatfile_shared_cases)
{
    json::Value doc;
    json::Error err;
    REQUIRE(json::parse(test::readText(test::testData() / "cheatfile_cases.json"), doc, err));
    const std::string sigsText = test::readText(test::repoRoot() / "tools/paradox-re/tests/data/target/sigs.ini");
    REQUIRE(!sigsText.empty());
    const SigsFile sigs = SigsFile::parse(sigsText);
    int n = 0, withSigs = 0;
    for (const json::Value& c : doc.find("cases")->items()) {
        const std::string name = c.find("name")->asString();
        json::Value file = *doc.find("base");
        bool applied = true;
        for (const json::Value& e : c.find("edits")->items()) applied = applied && applyEdit(file, e);
        CHECK_MSG(applied, name + ": could not apply the edits");
        std::vector<std::string> want;
        for (const json::Value& p : c.find("expect")->items()) want.push_back(p.asString());
        // "sigs": entries added to the sigs.ini for this case (capture signatures)
        const json::Value* extra = c.find("sigs");
        const SigsFile own = extra ? SigsFile::parse(sigsText + "\n" + extra->asString()) : SigsFile();
        if (extra) ++withSigs;
        const std::vector<std::string> got = strs(validate(file, extra ? &own : &sigs));
        CHECK_MSG(got == want, name + ":\n      got:" + joinLines(got) + "\n      expected:" + joinLines(want));
        ++n;
    }
    CHECK(n > 100);
    CHECK(withSigs >= 15);
}

TEST(cheatfile_loaded_fields)
{
    json::Value doc;
    json::Error err;
    REQUIRE(json::parse(test::readText(test::testData() / "cheatfile_cases.json"), doc, err));
    // the base file of the cases, written next to a sigs.ini so the loader finds it
    json::Value base = *doc.find("base");
    base.set("signatures", json::Value::string("sigs.ini"));
    const auto dir = test::workDir() / "loaded_fields";
    test::writeText(dir / "trainer.json", base.dump());
    test::writeText(dir / "sigs.ini", test::readText(test::repoRoot() / "tools/paradox-re/tests/data/target/sigs.ini"));
    const LoadResult r = loadCheatFile(dir / "trainer.json");
    CHECK_MSG(r.ok() && r.warningCount() == 0, joinLines(strs(r.problems)));
    const CheatFile& f = r.file;
    CHECK_EQ(f.game.builds.size(), size_t{2});
    CHECK_EQ(f.game.builds[0].peTimestamp, uint32_t{0x6B09C8BC});
    CHECK_EQ(f.game.builds[0].sizeOfImage, uint32_t{0x24A1000});
    CHECK_EQ(f.game.builds[0].label, std::string("v1.0"));
    CHECK(f.trainer.multiplayer == Multiplayer::Plugin);
    CHECK_EQ(f.trainer.plugin, std::string("testplugin"));
    const Cheat* bits = f.findCheat("flag_bit");
    REQUIRE(bits);
    CHECK(bits->action == Action::Bits && bits->mask == 4);
    CHECK(bits->requiredCheats == std::vector<std::string>{"god"});
    const Cheat* patch = f.findCheat("no_reload");
    REQUIRE(patch);
    CHECK(patch->bytes == (std::vector<uint8_t>{0x90, 0x90}));
    CHECK(patch->original == (std::vector<uint8_t>{0x74, 0x05}));
    CHECK_EQ(patch->site, std::string("g_game"));
    const Cheat* sel = f.findCheat("pick_flags");
    REQUIRE(sel && sel->options.size() == 2);
    CHECK_EQ(sel->options[1].name, std::string("All"));
    CHECK(sel->options[1].value.asInt64() == 255);
    const Cheat* plug = f.findCheat("sync");
    REQUIRE(plug);
    CHECK_EQ(plug->pluginCommand, std::string("resync"));
    CHECK(plug->hasArgs && plug->args.isObject());
    const Cheat* god = f.findCheat("god");
    REQUIRE(god);
    CHECK_EQ(god->hotkey, std::string("Ctrl+F5"));
    CHECK_EQ(god->warning, std::string("May break saves."));
    CHECK(f.findCategory("world") != nullptr);
    CHECK_EQ(f.categories.size(), size_t{3});
    CHECK_EQ(f.categories[0].id, std::string("player"));
    CHECK_EQ(f.categories[1].name, std::string("Money and resources"));
}

TEST(cheatfile_broken_files)
{
    struct Case {
        const char* text;
        std::vector<std::string> want;
    };
    const Case cases[] = {
        {"{\n  \"format\": 1,\n  \"format\": 1\n}",
         {"error: not valid JSON: duplicate key \"format\" in a JSON object (line 3, column 3)"}},
        {"[1, 2", {"error: not valid JSON: expected ',' or ']', found the end of the text (line 1, column 6)"}},
        {"{\"format\": NaN}", {"error: not valid JSON: NaN and Infinity are not numbers in JSON (line 1, column 12)"}},
        {"{\"format\": 1, \"game\": {\"id\": \"t\", \"name\": \"T\", \"process\": \"t.exe\"}, "
         "\"trainer\": {\"version\": \"1.0.0\", \"author\": \"a\", \"updated\": \"2026-01-01\", \"multiplayer\": \"local\"}, "
         "\"signatures\": \"missing.ini\", \"values\": {}, \"categories\": [], \"cheats\": []}",
         {"error: signatures: sigs.ini not found: " + (test::workDir() / "missing.ini").lexically_normal().make_preferred().string()}},
        {"{\"format\": 1, \"game\": {\"id\": \"t\", \"name\": \"T\", \"process\": \"t.exe\"}, "
         "\"trainer\": {\"version\": \"1.0.0\", \"author\": \"a\", \"updated\": \"2026-01-01\", \"multiplayer\": \"local\"}, "
         "\"values\": {\"v\": {\"type\": \"i32\", \"address\": \"sig + 1\"}}, \"categories\": [], \"cheats\": []}",
         {"error: top level: missing key \"signatures\"", "error: signatures: \"signatures\" is not set"}},
    };
    for (const Case& c : cases) {
        const LoadResult r = loadCheatFileText(c.text, test::workDir());
        const std::vector<std::string> got = strs(r.problems);
        CHECK_MSG(got == c.want, std::string(c.text) + "\n      got:" + joinLines(got) + "\n      expected:" + joinLines(c.want));
        CHECK(!r.ok());
    }
    const LoadResult missing = loadCheatFile(test::workDir() / "no-such-trainer.json");
    CHECK(!missing.ok());
    REQUIRE(missing.problems.size() == 1);
    CHECK(missing.problems[0].message.find("cheat file not found: ") == 0);
}

TEST(cheatfile_number_helpers)
{
    std::vector<uint8_t> b;
    CHECK(parseHexBytes("90 90", b) && b == (std::vector<uint8_t>{0x90, 0x90}));
    CHECK(parseHexBytes("9090ff", b) && b == (std::vector<uint8_t>{0x90, 0x90, 0xFF}));
    CHECK(!parseHexBytes("9", b));
    CHECK(!parseHexBytes("", b));
    CHECK(!parseHexBytes("zz", b));
    CHECK(!numberFits(ValueType::U8, json::Value::integer(255)).has_value());
    const std::optional<std::string> why = numberFits(ValueType::U8, json::Value::integer(256));
    CHECK(why && *why == "is out of range for u8 (0..255)");
    CHECK(!numberFits(ValueType::F32, json::Value::number(1e30)).has_value());
    CHECK(numberFits(ValueType::F32, json::Value::number(1e39)).has_value());
    CHECK(jsonToScalar(json::Value::integer(-5)) == Scalar::fromInt(-5));
}
