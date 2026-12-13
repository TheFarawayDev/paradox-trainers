// sigs.ini parsing, patterns and the resolve DSL (port of supremeruler2030/src/core/sigs.cpp).
#include <windows.h>

#include <cstring>
#include <map>

#include "paradox/process.h"
#include "paradox/sigs.h"
#include "test_framework.h"

using namespace paradox;

TEST(sigs_file_parse)
{
    const std::string text =
        "\xEF\xBB\xBF; comment\r\n"
        "# another\n"
        "[first]\n"
        "group    = Core\n"
        "desc     = \"quoted ; value\"   ; trailing comment\n"
        "pattern  = 48 8B 05 ? ? ? ?\n"
        "resolve  = +3 rip4\n"
        "kind     = address\n"
        "required = yes\n"
        "custom   = kept\n"
        "\n"
        "[Value_Sig]\n"
        "pattern = 4C 8B 48 ?\n"
        "resolve = +3 i8\n"
        "kind = VALUE\n"
        "rva = 0x10\n"
        "[bad]\n"
        "kind = pointer\n"
        "required = maybe\n"
        "rva = 12z\n"
        "no equals here\n"
        "[]\n"
        "[FIRST]\n"
        "pattern = 90\n";
    const SigsFile f = SigsFile::parse(text);
    REQUIRE(f.entries.size() == 3);
    // the later [FIRST] replaces [first], in its own position
    CHECK_EQ(f.entries[0].name, std::string("Value_Sig"));
    CHECK_EQ(f.entries[2].name, std::string("FIRST"));
    CHECK_EQ(f.entries[2].pattern, std::string("90"));
    const SigEntry* v = f.find("value_sig");
    REQUIRE(v);
    CHECK(v->isValue);
    CHECK_EQ(v->manualRva, uint64_t{0x10});
    CHECK_EQ(v->line, 12);
    const SigEntry* b = f.find("BAD");
    REQUIRE(b);
    CHECK(!b->isValue);
    CHECK_EQ(b->manualRva, uint64_t{0});
    const std::vector<std::string> expected = {
        "line 21: expected 'key = value'",
        "line 22: bad section header",
        "line 23: duplicate signature [FIRST] (line 3); the later one wins",
        "[bad] line 18: unknown kind 'pointer' (expected address|value)",
        "[bad] line 19: bad boolean 'maybe' for required",
        "[bad] line 20: bad rva '12z'",
    };
    CHECK_EQ(f.warnings.size(), expected.size());
    for (size_t i = 0; i < expected.size() && i < f.warnings.size(); ++i) CHECK_EQ(f.warnings[i], expected[i]);

    // the first definition (before it was replaced) parsed its values like sigs.cpp
    const SigsFile g = SigsFile::parse("[a]\ndesc = \"quoted ; value\"   ; c\nrequired = on\ncustom = 1\ncustom = 2\n");
    REQUIRE(g.entries.size() == 1);
    CHECK_EQ(g.entries[0].desc, std::string("quoted ; value"));
    CHECK(g.entries[0].required);
    REQUIRE(g.entries[0].extra.size() == 1);
    CHECK_EQ(g.entries[0].extra[0].second, std::string("2"));
}

TEST(sigs_target_file_loads)
{
    SigsFile f;
    std::string err;
    REQUIRE(SigsFile::load(test::repoRoot() / "tools/paradox-re/tests/data/target/sigs.ini", f, err));
    CHECK_EQ(f.entries.size(), size_t{12});
    CHECK(f.warnings.empty());
    CHECK(f.find("g_game") && !f.find("g_game")->isValue);
    CHECK(f.find("country_size") && f.find("country_size")->isValue);
    CHECK(!SigsFile::load(test::workDir() / "no-such-file.ini", f, err));
    CHECK(err.find("signature file not found") == 0);
}

TEST(sigs_patterns)
{
    Pattern p;
    REQUIRE(parsePattern("48 8B 05 ? ?? 488B,0x90\t????", p));
    const std::vector<int16_t> want = {0x48, 0x8B, 0x05, -1, -1, 0x48, 0x8B, 0x90, -1, -1};
    CHECK(p.bytes == want);
    CHECK(!parsePattern("", p));
    CHECK(!parsePattern("? ??", p));
    CHECK(!parsePattern("4", p));
    CHECK(!parsePattern("GG", p));
    CHECK(!parsePattern("0x", p));

    const uint8_t data[] = {0x90, 0x48, 0x8B, 0x48, 0x8B, 0x05, 0x48, 0x8B};
    REQUIRE(parsePattern("48 8B", p));
    CHECK(findAll(p, data, 0, sizeof data) == (std::vector<size_t>{1, 3, 6}));
    CHECK(findAll(p, data, 0, 7) == (std::vector<size_t>{1, 3}));   // must lie wholly inside the range
    CHECK(findAll(p, data, 2, sizeof data) == (std::vector<size_t>{3, 6}));
    CHECK(findAll(p, data, 0, sizeof data, 2).size() == 2);
    REQUIRE(parsePattern("? 8B ? 8B", p));
    CHECK(findAll(p, data, 0, sizeof data) == (std::vector<size_t>{1}));
}

namespace {

// A small synthetic module: .text at 0x1000 (code), .data at 0x2000 (writable).
struct FakeModule {
    ModuleImage img;
    std::map<uint64_t, uint8_t> remote;   // target memory outside the local copy's static parts

    FakeModule()
    {
        img.base = 0x140000000;
        img.sizeOfImage = 0x3000;
        img.sizeOfHeaders = 0x400;
        img.bytes.assign(0x3000, 0xCC);
        img.sections.push_back({".text", 0x1000, 0x1000, IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ});
        img.sections.push_back({".data", 0x2000, 0x1000, IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE});
        img.textBegin = 0x1000;
        img.textEnd = 0x2000;
        // 0x1100: mov rax, [rip + disp] -> 0x2010 ; test rax, rax
        put(0x1100, {0x48, 0x8B, 0x05});
        put32(0x1103, 0x2010 - (0x1103 + 4));
        put(0x1107, {0x48, 0x85, 0xC0});
        // 0x1200: call 0x1500
        put(0x1200, {0xE8});
        put32(0x1201, 0x1500 - (0x1200 + 5));
        put(0x1205, {0x5D, 0x5E, 0x5F});
        // 0x1300: cmp byte ptr [rip + disp], 7 (rip4+1) -> 0x2020 ; then imm8 field offset
        put(0x1300, {0x80, 0x3D});
        put32(0x1302, 0x2020 - (0x1302 + 4 + 1));
        put(0x1306, {0x07, 0x4C, 0x8B, 0x48, 0xF8, 0x49, 0xFF});
        // ambiguous: twice
        put(0x1400, {0xAA, 0xBB, 0xCC, 0xDD});
        put(0x1410, {0xAA, 0xBB, 0xCC, 0xDD});
        // .data in the local copy is stale on purpose: deref must read the target instead
        put(0x2010, {0, 0, 0, 0, 0, 0, 0, 0});
        const uint64_t heap = 0x7FF012345678;
        for (int i = 0; i < 8; ++i) remote[img.base + 0x2010 + i] = static_cast<uint8_t>(heap >> (8 * i));
    }
    void put(uint32_t rva, std::initializer_list<uint8_t> b)
    {
        std::memcpy(img.bytes.data() + rva, b.begin(), b.size());
    }
    void put32(uint32_t rva, int32_t v) { std::memcpy(img.bytes.data() + rva, &v, 4); }

    MemoryReadFn reader()
    {
        return [this](uint64_t a, void* out, size_t n) {
            auto* o = static_cast<uint8_t*>(out);
            for (size_t i = 0; i < n; ++i) {
                auto it = remote.find(a + i);
                if (it != remote.end()) o[i] = it->second;
                else if (a + i >= img.base && a + i < img.base + img.bytes.size()) o[i] = img.bytes[a + i - img.base];
                else return false;
            }
            return true;
        };
    }

    SigResult resolve(const std::string& pattern, const std::string& steps, bool isValue = false, uint64_t rva = 0)
    {
        SigEntry e;
        e.name = "t";
        e.pattern = pattern;
        e.resolve = steps;
        e.isValue = isValue;
        e.manualRva = rva;
        return resolveEntry(e, img, reader());
    }
};

}  // namespace

TEST(sigs_resolve_steps)
{
    FakeModule m;
    const uint64_t B = m.img.base;
    SigResult r = m.resolve("48 8B 05 ? ? ? ? 48 85 C0", "+3 rip4");
    CHECK(r.status == SigStatus::Ok);
    CHECK_EQ(r.result, B + 0x2010);
    CHECK_EQ(r.matchAt, B + 0x1100);
    r = m.resolve("48 8B 05 ? ? ? ? 48 85 C0", "+3 rip4 deref");
    CHECK(r.ok());
    CHECK_EQ(r.result, uint64_t{0x7FF012345678});   // read from the target, not the local copy
    r = m.resolve("E8 ? ? ? ? 5D 5E", "call");
    CHECK_EQ(r.result, B + 0x1500);
    r = m.resolve("80 3D ? ? ? ? 07", "+2 rip4+1");
    CHECK_EQ(r.result, B + 0x2020);
    r = m.resolve("4C 8B 48 ? 49 FF", "+3 i8", true);
    CHECK(r.ok());
    CHECK_EQ(r.result, static_cast<uint64_t>(-8));   // i8 sign-extends
    r = m.resolve("4C 8B 48 ? 49 FF", "+3 u8", true);
    CHECK_EQ(r.result, uint64_t{0xF8});
    r = m.resolve("4C 8B 48 ? 49 FF", "+0x3 -1 +1 u8", true);
    CHECK_EQ(r.result, uint64_t{0xF8});
    r = m.resolve("48 8B 05 ? ? ? ? 48 85 C0", "+3 u32", true);
    CHECK_EQ(r.result, uint64_t{0x2010 - (0x1103 + 4)});
    r = m.resolve("", "rva", false, 0x2040);
    CHECK(r.status == SigStatus::Manual);
    CHECK_EQ(r.result, B + 0x2040);
}

TEST(sigs_resolve_failures)
{
    FakeModule m;
    const uint64_t B = m.img.base;
    SigResult r = m.resolve("AA BB CC DD", "");
    CHECK(r.status == SigStatus::Ambiguous);
    CHECK_EQ(r.error, std::string("2 matches"));
    CHECK_EQ(r.matches, size_t{2});
    r = m.resolve("12 34 56 78", "");
    CHECK(r.status == SigStatus::NotFound);
    CHECK_EQ(r.error, std::string("pattern not found"));
    r = m.resolve("12 34 56 78", "", false, 0x1234);
    CHECK(r.status == SigStatus::Manual);
    CHECK_EQ(r.result, B + 0x1234);
    CHECK_EQ(r.error, std::string("pattern: pattern not found; using manual rva"));
    r = m.resolve("12 34 56 78", "", true, 0x44);
    CHECK_EQ(r.result, uint64_t{0x44});   // kind = value: the rva key is the value
    r = m.resolve("", "");
    CHECK(r.status == SigStatus::NotFound);
    CHECK_EQ(r.error, std::string("no pattern"));
    r = m.resolve("ZZ", "");
    CHECK(r.status == SigStatus::BadResolve);
    CHECK_EQ(r.error, std::string("invalid pattern"));
    r = m.resolve("48 8B 05", "+3 bogus");
    CHECK(r.status == SigStatus::BadResolve);
    CHECK_EQ(r.error, std::string("unknown step 'bogus'"));
    r = m.resolve("48 8B 05", "+3 i8");
    CHECK_EQ(r.error, std::string("'i8' requires kind = value"));
    r = m.resolve("48 8B 05", "+3", true);
    CHECK_EQ(r.error, std::string("kind = value needs an i8/u8/i16/u16/i32/u32 step"));
    r = m.resolve("48 8B 05", "u8 +1", true);
    CHECK_EQ(r.error, std::string("step '+1' after a value read"));
    r = m.resolve("48 8B 05", "call");
    CHECK(r.error.find("call: expected E8/E9") == 0);
    r = m.resolve("48 8B 05", "rip4+17");
    CHECK_EQ(r.error, std::string("bad step 'rip4+17' (expected rip4 or rip4+K)"));
    r = m.resolve("48 8B 05", "+x");
    CHECK_EQ(r.error, std::string("bad offset '+x'"));
    r = m.resolve("48 8B 05", "rva");
    CHECK_EQ(r.error, std::string("rva step but no 'rva' key set"));
    r = m.resolve("48 8B 05", "-0x140001100");
    CHECK_EQ(r.error, std::string("resolved to null"));
    r = m.resolve("48 8B 05", "+0x10000 deref");
    CHECK(r.error.find("deref: cannot read at") == 0);
    ModuleImage empty;
    SigEntry e;
    e.pattern = "90";
    CHECK_EQ(resolveEntry(e, empty, {}).error, std::string("game module not parsed"));
}

TEST(sigs_target_exe_on_disk)
{
    const auto exe = test::targetExe();
    REQUIRE(!exe.empty());
    ModuleImage img;
    std::string err;
    REQUIRE(ModuleImage::fromFile(exe, img, err));
    CHECK(img.textEnd > img.textBegin);
    CHECK(img.timestamp != 0);
    SigsFile f;
    REQUIRE(SigsFile::load(test::repoRoot() / "tools/paradox-re/tests/data/target/sigs.ini", f, err));
    const std::map<std::string, uint64_t> values = {
        {"game_off_world", 0x8}, {"world_off_countries", 0x10}, {"country_off_treasury", 0x18},
        {"country_off_population", 0x24}, {"session_off_player", 0x18}, {"player_off_inventory", 0x28},
        {"inventory_off_gold", 0x4}, {"inventory_off_score", 0x10}, {"game_off_player", 0x10}, {"country_size", 0x38},
    };
    for (const SigEntry& e : f.entries) {
        const SigResult r = resolveEntry(e, img, {});
        CHECK_MSG(r.status == SigStatus::Ok, e.name + ": " + sigStatusName(r.status) + " " + r.error);
        auto it = values.find(e.name);
        if (it != values.end()) CHECK_MSG(r.result == it->second, e.name + " = " + std::to_string(r.result));
        else CHECK_MSG(img.sectionAt(r.result - img.base) != nullptr, e.name + " points into the image");
    }
}

// Anti-cheat module names (process.h); matched case-insensitively, '*' = prefix.
TEST(process_anticheat_names)
{
    struct Case {
        const char* module;
        const char* product;
    };
    const Case cases[] = {
        {"EasyAntiCheat_x64.dll", "EasyAntiCheat"}, {"easyanticheat.sys", "EasyAntiCheat"},
        {"BEClient_x64.dll", "BattlEye"},           {"vgk.sys", "Vanguard"},
        {"npggNT64.des", "nProtect GameGuard"},     {"GameMon64.des", "nProtect GameGuard"},
        {"x3.xem", "XIGNCODE"},                     {"XIGNCODE.dll", "XIGNCODE"},
        {"pbcl.dll", "PunkBuster"},                 {"PBSV.DLL", "PunkBuster"},
        {"cod.exe", "Ricochet"},
    };
    for (const Case& c : cases) {
        const char* got = antiCheatForModule(c.module);
        CHECK_MSG(got && std::string(got) == c.product, c.module);
    }
    for (const char* ok : {"target.exe", "kernel32.dll", "SupremeRuler2030.exe", "x3.dll", "pbcl2.dll", "vg.dll"})
        CHECK_MSG(antiCheatForModule(ok) == nullptr, ok);
    CHECK(knownAntiCheatModules().size() >= 7);
}
