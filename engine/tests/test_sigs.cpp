// sigs.ini parsing, patterns and the resolve DSL (port of supremeruler2030/src/core/sigs.cpp).
#include <windows.h>

#include <cstring>
#include <map>
#include <vector>

#include "paradox/process.h"
#include "capture.h"   // engine/src (internal): the cave code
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
        "[bad] line 18: unknown kind 'pointer' (expected address|value|capture)",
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

// The scan range covers ".text" and the code sections that follow it without a gap: a Unity IL2CPP
// game's GameAssembly.dll keeps the game's own code in an "il2cpp" section right behind ".text".
TEST(sigs_scan_range_covers_adjacent_code_sections)
{
    struct Sec {
        const char* name;
        uint32_t rva, vsize, flags;
    };
    const uint32_t code = IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ;
    const uint32_t data = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ;
    auto headers = [](const std::vector<Sec>& secs, uint32_t sizeOfImage) {
        std::vector<uint8_t> h(0x400, 0);
        IMAGE_DOS_HEADER dos{};
        dos.e_magic = IMAGE_DOS_SIGNATURE;
        dos.e_lfanew = 0x80;
        std::memcpy(h.data(), &dos, sizeof dos);
        IMAGE_NT_HEADERS64 nt{};
        nt.Signature = IMAGE_NT_SIGNATURE;
        nt.FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
        nt.FileHeader.NumberOfSections = static_cast<WORD>(secs.size());
        nt.FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER64);
        nt.FileHeader.TimeDateStamp = 0x6A001234;
        nt.OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
        nt.OptionalHeader.SectionAlignment = 0x1000;
        nt.OptionalHeader.SizeOfImage = sizeOfImage;
        nt.OptionalHeader.SizeOfHeaders = 0x400;
        nt.OptionalHeader.ImageBase = 0x180000000;
        std::memcpy(h.data() + 0x80, &nt, sizeof nt);
        size_t off = 0x80 + sizeof nt;
        for (const Sec& s : secs) {
            IMAGE_SECTION_HEADER sh{};
            const size_t len = std::strlen(s.name);
            std::memcpy(sh.Name, s.name, len < 8 ? len : 8);
            sh.VirtualAddress = s.rva;
            sh.Misc.VirtualSize = s.vsize;
            sh.Characteristics = s.flags;
            std::memcpy(h.data() + off, &sh, sizeof sh);
            off += sizeof sh;
        }
        return h;
    };
    std::string err;

    // .text ends inside its last page; il2cpp starts on the next page; a later code section behind
    // a data section is not part of the range.
    ModuleImage img;
    auto h = headers({{".text", 0x1000, 0x1ACB, code}, {"il2cpp", 0x3000, 0x18AC, code}, {".rdata", 0x5000, 0x800, data},
                      {".stub", 0x6000, 0x100, code}}, 0x7000);
    REQUIRE(img.parseHeaders(h.data(), h.size(), err));
    CHECK_EQ(img.textBegin, uint32_t{0x1000});
    CHECK_EQ(img.textEnd, uint32_t{0x48AC});
    CHECK_EQ(img.timestamp, uint32_t{0x6A001234});

    // A pattern in the second code section is found, one in the later section is not.
    img.base = 0x180000000;
    img.bytes.assign(0x7000, 0);
    const uint8_t marker[] = {0x48, 0x8B, 0x05, 0x11, 0x22, 0x33, 0x44, 0xC3};
    std::memcpy(img.bytes.data() + 0x3400, marker, sizeof marker);
    const uint8_t stub[] = {0x48, 0x8B, 0x0D, 0x55, 0x66, 0x77, 0x88, 0xC3};
    std::memcpy(img.bytes.data() + 0x6010, stub, sizeof stub);
    SigEntry e;
    e.name = "in_il2cpp";
    e.pattern = "48 8B 05 ? ? ? ? C3";
    SigResult r = resolveEntry(e, img, {});
    CHECK_MSG(r.status == SigStatus::Ok, sigStatusName(r.status) + std::string(" ") + r.error);
    CHECK_EQ(r.result, img.base + 0x3400);
    e.name = "in_stub";
    e.pattern = "48 8B 0D ? ? ? ? C3";
    r = resolveEntry(e, img, {});
    CHECK(r.status != SigStatus::Ok);

    // A gap of a whole page between two code sections ends the range.
    ModuleImage gap;
    h = headers({{".text", 0x1000, 0x1000, code}, {"il2cpp", 0x3000, 0x1000, code}}, 0x4000);
    REQUIRE(gap.parseHeaders(h.data(), h.size(), err));
    CHECK_EQ(gap.textBegin, uint32_t{0x1000});
    CHECK_EQ(gap.textEnd, uint32_t{0x2000});

    // Without a section named .text the first code section starts the range, and it grows the same way.
    ModuleImage other;
    h = headers({{".rdata", 0x1000, 0x1000, data}, {"CODE", 0x2000, 0x1000, code}, {"CODE2", 0x3000, 0x234, code}}, 0x4000);
    REQUIRE(other.parseHeaders(h.data(), h.size(), err));
    CHECK_EQ(other.textBegin, uint32_t{0x2000});
    CHECK_EQ(other.textEnd, uint32_t{0x3234});
}

// ---------------------------------------------------------------------------------------------
// kind = capture entries (sigs.h) and the code the engine writes for them (src/capture.h).
TEST(sigs_capture_entries)
{
    const SigsFile f = SigsFile::parse(
        "[wallet]\n"
        "pattern  = E8 ? ? ? ? F2 0F 10 41 38 48 FF 41 30 C3\n"
        "resolve  = +5\n"
        "kind     = capture\n"
        "register = RCX\n"
        "steal    = 9\n"
        "live     = 2000\n"
        "[plain]\n"
        "pattern = 48 8B 05 ? ? ? ?\n"
        "resolve = +3 rip\n"
        "[forever]\n"
        "pattern = 41 57 48 83 EC 20\n"
        "kind = capture\n"
        "register = r15\n"
        "steal = 6\n");
    CHECK_MSG(f.warnings.empty(), f.warnings.empty() ? "" : f.warnings[0]);
    const SigEntry* w = f.find("wallet");
    REQUIRE(w);
    CHECK(w->isCapture && !w->isValue);
    CHECK_EQ(std::string(w->kindName()), std::string("capture"));
    CHECK_EQ(w->registerName, std::string("rcx"));
    CaptureSpec spec;
    CHECK(captureProblems(*w, &spec).empty());
    CHECK_EQ(spec.reg, 1);
    CHECK_EQ(spec.steal, 9);
    CHECK_EQ(spec.liveMs, 2000);
    CHECK_EQ(spec.siteOffset, size_t{5});
    CHECK(spec.original == (std::vector<uint8_t>{0xF2, 0x0F, 0x10, 0x41, 0x38, 0x48, 0xFF, 0x41, 0x30}));
    const SigEntry* p = f.find("plain");
    REQUIRE(p);
    CHECK(!p->isCapture);
    CHECK_EQ(std::string(p->kindName()), std::string("address"));
    const SigEntry* e = f.find("forever");
    REQUIRE(e);
    CHECK(captureProblems(*e, &spec).empty());
    CHECK_EQ(spec.reg, 15);
    CHECK_EQ(spec.liveMs, 0);   // no live guard
    CHECK_EQ(spec.siteOffset, size_t{0});

    const char* names[] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"};
    for (int i = 0; i < 16; ++i) CHECK_EQ(captureRegisterIndex(names[i]), i);
    const char* names32[] = {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"};
    for (int i = 0; i < 8; ++i) CHECK_EQ(captureRegisterIndex(names32[i]), i);
    for (const char* bad : {"", "cx", "r8d", "r16", "xmm0", "rip", "RCX "}) CHECK_MSG(captureRegisterIndex(bad) < 0, bad);

    // a bad capture never resolves
    const SigsFile bad = SigsFile::parse("[x]\npattern = 48 89 5C 24 08\nkind = capture\nregister = rcx\nsteal = 4\n");
    REQUIRE(bad.find("x"));
    CHECK(!captureProblems(*bad.find("x")).empty());
    ModuleImage img;
    img.bytes = {0x48, 0x89, 0x5C, 0x24, 0x08, 0xC3, 0, 0};
    img.textBegin = 0;
    img.textEnd = 8;
    const SigResult r = resolveEntry(*bad.find("x"), img, nullptr);
    CHECK(r.status == SigStatus::BadResolve);
    CHECK_MSG(r.error.find("steal") != std::string::npos, r.error);
}

TEST(capture_cave_code)
{
    using namespace paradox::detail;
    const uint64_t cave = 0x7FF700000000ull, site = cave + 0x100000;
    CaptureSpec spec;
    spec.reg = 1;   // rcx
    spec.steal = 9;
    spec.original = {0xF2, 0x0F, 0x10, 0x41, 0x38, 0x48, 0xFF, 0x41, 0x30};
    const std::vector<uint8_t> want = {
        0x48, 0x89, 0x0D, 0xF9, 0x0F, 0x00, 0x00,               // mov [rip + 0xFF9], rcx   -> cave + 0x1000
        0x50,                                                   // push rax
        0x48, 0x8B, 0x05, 0xF9, 0x0F, 0x00, 0x00,               // mov rax, [rip + 0xFF9]   -> cave + 0x1008
        0x48, 0x8D, 0x40, 0x01,                                 // lea rax, [rax + 1]
        0x48, 0x89, 0x05, 0xEE, 0x0F, 0x00, 0x00,               // mov [rip + 0xFEE], rax   -> cave + 0x1008
        0x58,                                                   // pop rax
        0xF2, 0x0F, 0x10, 0x41, 0x38, 0x48, 0xFF, 0x41, 0x30,   // the stolen bytes
        0xE9, 0xE0, 0xFF, 0x0F, 0x00,                           // jmp site + 9
    };
    CHECK(buildCaveCode(cave, site, spec) == want);
    static_assert(kCaveSlotOffset == 0x1000 && kCaveHitsOffset == 0x1008, "the displacements above assume this layout");
    // nothing in the cave before the stolen bytes changes flags: only mov, push, lea, pop
    spec.reg = 15;
    std::vector<uint8_t> code = buildCaveCode(cave, site, spec);
    CHECK(code[0] == 0x4C && code[1] == 0x89 && code[2] == 0x3D);   // mov [rip + d], r15
    spec.reg = 4;
    code = buildCaveCode(cave, site, spec);
    CHECK(code[0] == 0x48 && code[1] == 0x89 && code[2] == 0x25);   // mov [rip + d], rsp
    // the site: jmp cave, then nops up to the end of the stolen bytes; backwards jumps work too
    CHECK(buildSiteJump(cave, site, 9) == (std::vector<uint8_t>{0xE9, 0xFB, 0xFF, 0xEF, 0xFF, 0x90, 0x90, 0x90, 0x90}));
    CHECK(buildSiteJump(site + 0x2000, site, 5) == (std::vector<uint8_t>{0xE9, 0xFB, 0x1F, 0x00, 0x00}));
}

// The same caves in a 32-bit game: absolute addresses instead of rip-relative ones.
TEST(cave_code_of_a_32bit_game)
{
    using namespace paradox::detail;
    const uint64_t cave = 0x00F00000ull, site = 0x0049BA70ull;
    CaptureSpec spec;
    spec.reg = 1;   // ecx
    spec.steal = 6;
    spec.original = {0x55, 0x89, 0xE5, 0x83, 0xEC, 0x3C};
    CHECK(buildCaveCode(cave, site, spec, true) == (std::vector<uint8_t>{
        0x89, 0x0D, 0x00, 0x10, 0xF0, 0x00,                     // mov [0xF01000], ecx
        0x50,                                                   // push eax
        0xA1, 0x08, 0x10, 0xF0, 0x00,                           // mov eax, [0xF01008]
        0x8D, 0x40, 0x01,                                       // lea eax, [eax + 1]
        0xA3, 0x08, 0x10, 0xF0, 0x00,                           // mov [0xF01008], eax
        0x58,                                                   // pop eax
        0x55, 0x89, 0xE5, 0x83, 0xEC, 0x3C,                     // the stolen bytes
        0xE9, 0x56, 0xBA, 0x59, 0xFF,                           // jmp site + 6
    }));
    std::vector<CaveToken> code;
    REQUIRE(parseCaveText("3B 0D slot 8B 41 @2 E9 site+6", code));
    CHECK(buildPatchCave(cave, site, code, {0xFF, 0x41, 0x04, 0x8B, 0x41, 0x04}, true) == (std::vector<uint8_t>{
        0x3B, 0x0D, 0x00, 0x10, 0xF0, 0x00, 0x8B, 0x41, 0x04, 0xE9, 0x68, 0xBA, 0x59, 0xFF}));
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
