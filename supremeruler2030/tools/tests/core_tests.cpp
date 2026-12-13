// Console tests for the core module (not part of the DLL).
// Build (x64 Native Tools prompt, from the project root):
//   cl /nologo /std:c++20 /EHsc /W4 /Od /utf-8 /DWIN32_LEAN_AND_MEAN /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS
//      /I src /I third_party/minhook/include tools/tests/core_tests.cpp src/core/*.cpp
//      third_party/minhook/src/*.c third_party/minhook/src/hde/hde64.c /Fo:build_check/tests/ /Fe:build_check/core_tests.exe
// Run from the project root: build_check\core_tests.exe   (exit code 0 = all passed)
#include "core/core.h"
#include "core/sigs_detail.h"
#include "net/wire.h"
#include "../../third_party/minhook/src/hde/hde64.h"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace sc;

static int g_failed = 0;
static int g_passed = 0;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (cond) ++g_passed;                                                          \
        else { ++g_failed; std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
    } while (0)

static std::wstring TestDir() {
    std::wstring d = L"build_check\\tests\\";
    CreateDirectoryW(L"build_check", nullptr);
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}

// ---------------------------------------------------------------- patterns
static void TestPatterns() {
    std::printf("patterns\n");
    mem::Pattern p;
    CHECK(mem::ParsePattern("48 8B 05 ? ? ? ? 48 85 C0", p));
    CHECK(p.bytes.size() == 10);
    CHECK(p.bytes[0] == 0x48 && p.bytes[2] == 0x05 && p.bytes[3] == -1 && p.bytes[6] == -1 && p.bytes[9] == 0xC0);
    CHECK(mem::ParsePattern("e8 ?? ?? ?? ?? 90", p) && p.bytes.size() == 6 && p.bytes[1] == -1 && p.bytes[5] == 0x90);
    CHECK(mem::ParsePattern("488B05 ????", p) && p.bytes.size() == 5 && p.bytes[1] == 0x8B && p.bytes[4] == -1);
    CHECK(!mem::ParsePattern("", p));
    CHECK(!mem::ParsePattern("? ? ?", p));
    CHECK(!mem::ParsePattern("4G 00", p));
    CHECK(!mem::ParsePattern("480", p));

    std::vector<uint8_t> buf(1 << 20);
    uint32_t x = 12345;
    for (auto& b : buf) { x = x * 1103515245u + 12345u; b = static_cast<uint8_t>((x >> 16) & 0x7F); } // never >= 0x80
    const uint8_t sig[] = {0xDE, 0xAD, 0x11, 0x22, 0x33, 0xBE, 0xEF};
    const size_t at[] = {0, 1000, 500000, buf.size() - sizeof sig};
    for (size_t off : at) std::memcpy(buf.data() + off, sig, sizeof sig);
    const auto begin = reinterpret_cast<uintptr_t>(buf.data());
    const auto end = begin + buf.size();

    CHECK(mem::ParsePattern("DE AD ? ? ? BE EF", p));
    auto hits = mem::FindAll(p, begin, end, 64);
    CHECK(hits.size() == 4);
    if (hits.size() == 4)
        for (size_t i = 0; i < 4; ++i) CHECK(hits[i] == begin + at[i]);
    CHECK(mem::FindAll(p, begin, end, 2).size() == 2);
    CHECK(mem::FindAll(p, begin, end, 0).size() == 4);
    CHECK(mem::FindAll(p, begin + 1, end, 64).size() == 3);
    CHECK(mem::FindAll(p, begin, end - 1, 64).size() == 3);          // last match no longer fits
    CHECK(mem::ParsePattern("? AD 11 ? 33", p));
    hits = mem::FindAll(p, begin, end, 64);
    CHECK(hits.size() == 4 && !hits.empty() && hits[0] == begin);
    CHECK(mem::ParsePattern("FF FF FF", p) && mem::FindAll(p, begin, end).empty());
    CHECK(mem::FindAll(p, begin, begin + 2).empty());                 // range shorter than pattern

    // Many matches beyond the internal chunk size.
    std::vector<uint8_t> many(10000, 0xAB);
    CHECK(mem::ParsePattern("AB AB", p));
    CHECK(mem::FindAll(p, reinterpret_cast<uintptr_t>(many.data()), reinterpret_cast<uintptr_t>(many.data()) + many.size(), 0).size() == 9999);
    CHECK(mem::FindAll(p, reinterpret_cast<uintptr_t>(many.data()), reinterpret_cast<uintptr_t>(many.data()) + many.size(), 300).size() == 300);
}

// ---------------------------------------------------------------- resolve DSL
static void Put32(uint8_t* p, int32_t v) { std::memcpy(p, &v, 4); }

static void TestResolve() {
    std::printf("resolve DSL\n");
    alignas(16) static uint8_t buf[512];
    std::memset(buf, 0x90, sizeof buf);
    const auto base = reinterpret_cast<uintptr_t>(buf);
    // 0x00: mov rax, [rip+X] -> 0x40
    buf[0x00] = 0x48; buf[0x01] = 0x8B; buf[0x02] = 0x05; Put32(buf + 0x03, 0x40 - 0x07);
    // 0x10: cmp byte ptr [rip+X], imm8 -> 0x50  (disp32 at 0x12, then imm8)
    buf[0x10] = 0x80; buf[0x11] = 0x3D; Put32(buf + 0x12, 0x50 - 0x17); buf[0x16] = 0x01;
    // 0x20: call -> 0x80 ; 0x28: jmp -> 0x88
    buf[0x20] = 0xE8; Put32(buf + 0x21, 0x80 - 0x25);
    buf[0x28] = 0xE9; Put32(buf + 0x29, 0x88 - 0x2D);
    // 0x30: mov eax, [rcx+0x1234]; 0x38: imm8 0xF0; 0x3A: u16 0xBEEF
    buf[0x30] = 0x8B; buf[0x31] = 0x81; Put32(buf + 0x32, 0x1234);
    buf[0x38] = 0xF0;
    buf[0x3A] = 0xEF; buf[0x3B] = 0xBE;
    // 0x40: pointer to 0x90 ; 0x48: bad pointer
    const uint64_t ptr = base + 0x90;
    std::memcpy(buf + 0x40, &ptr, 8);
    const uint64_t bad = 0x10;
    std::memcpy(buf + 0x48, &bad, 8);
    // 0x60: negative i32
    Put32(buf + 0x60, -8);

    uint64_t out = 0;
    std::string err;
    auto R = [&](const char* dsl, uintptr_t match, bool isValue, uint64_t rva = 0) {
        return sigs::detail::ResolveAt(dsl, match, base, rva, isValue, out, err);
    };
    CHECK(R("+3 rip4", base, false) && out == base + 0x40);
    CHECK(R("+0x3 RIP4", base, false) && out == base + 0x40);
    CHECK(R("+2 rip4+1", base + 0x10, false) && out == base + 0x50);
    CHECK(R("call", base + 0x20, false) && out == base + 0x80);
    CHECK(R("call", base + 0x28, false) && out == base + 0x88);
    CHECK(R("+3 rip4 deref", base, false) && out == base + 0x90);
    CHECK(R("", base + 0x20, false) && out == base + 0x20);
    CHECK(R("+0x10 -0x8", base, false) && out == base + 8);
    CHECK(R("+2 u32", base + 0x30, true) && out == 0x1234);
    CHECK(R("+2 i32", base + 0x30, true) && out == 0x1234);
    CHECK(R("+8 i8", base + 0x30, true) && out == static_cast<uint64_t>(-16));
    CHECK(R("+8 u8", base + 0x30, true) && out == 0xF0);
    CHECK(R("+10 u16", base + 0x30, true) && out == 0xBEEF);
    CHECK(R("+10 i16", base + 0x30, true) && out == static_cast<uint64_t>(static_cast<int64_t>(static_cast<int16_t>(0xBEEF))));
    CHECK(R("i32", base + 0x60, true) && out == static_cast<uint64_t>(-8));
    CHECK(R("rva", 0, false, 0x40) && out == base + 0x40);
    CHECK(R("rva deref", 0, false, 0x40) && out == base + 0x90);
    CHECK(R("rva +2 u32", 0, true, 0x30) && out == 0x1234);

    CHECK(!R("rva", 0, false) && !err.empty());                     // no manual rva
    CHECK(!R("bogus", base, false) && err.find("bogus") != std::string::npos);
    CHECK(!R("+2 u32", base + 0x30, false));                        // width read on address kind
    CHECK(!R("+3 rip4", base, true));                               // value kind without read
    CHECK(!R("+0x48 deref deref", base, false));                    // deref of bad pointer
    CHECK(!R("call", base, false));                                 // not E8/E9
    CHECK(!R("+2 u32 +1", base + 0x30, true));                      // step after value
    CHECK(!R("rip4+x", base, false));
    CHECK(!R("+zz", base, false));
    CHECK(!R("deref", 0x10, false));                                // unreadable cursor
    CHECK(!R("+0x48 deref -0x10", base, false));                    // resolves to null
}

// ---------------------------------------------------------------- wire
static void TestWire() {
    std::printf("wire\n");
    wire::Writer w(wire::Type::CmdCommit, 0xA1B2C3D4);
    w.u8(7).u16(0xBEEF).u32(0xDEADBEEF).u64(0x0123456789ABCDEFull).i32(-5).i64(-6).f32(1.5f).f64(-2.25).str("hello");
    std::vector<uint8_t> blob = {1, 2, 3};
    w.blob(blob);
    std::vector<uint8_t> msg = w.finish();
    wire::Reader r(msg);
    wire::Header h{};
    CHECK(r.header(h));
    CHECK(h.type == static_cast<uint8_t>(wire::Type::CmdCommit) && h.session == 0xA1B2C3D4 && h.size == msg.size() - sizeof(wire::Header));
    CHECK(r.u8() == 7);
    CHECK(r.u16() == 0xBEEF);
    CHECK(r.u32() == 0xDEADBEEF);
    CHECK(r.u64() == 0x0123456789ABCDEFull);
    CHECK(r.i32() == -5);
    CHECK(r.i64() == -6);
    CHECK(r.f32() == 1.5f);
    CHECK(r.f64() == -2.25);
    CHECK(r.str() == "hello");
    CHECK(r.blob() == blob);
    CHECK(r.done());
    CHECK(r.u8() == 0 && !r.ok());                                   // read past end fails

    // Truncated message: header size mismatch.
    std::vector<uint8_t> trunc(msg.begin(), msg.end() - 1);
    wire::Reader rt(trunc);
    CHECK(!rt.header(h));
    // Corrupt string length.
    wire::Writer raw;
    raw.u32(1000).u8('x');
    wire::Reader rr(raw.finish());
    CHECK(rr.str().empty() && !rr.ok());
    // Raw writer has no header.
    wire::Writer raw2;
    raw2.u32(42);
    CHECK(raw2.finish().size() == 4);
}

// ---------------------------------------------------------------- cfg
static void TestConfig() {
    std::printf("cfg\n");
    const std::wstring path = TestDir() + L"cfg_test.ini";
    DeleteFileW(path.c_str());
    cfg::Load(path);
    CHECK(cfg::GetInt("ui.missing", 7) == 7);
    cfg::SetInt("ui.toggle_key", 0x2D);
    cfg::SetFloat("ui.scale", 1.25f);
    cfg::SetBool("sync.enabled", true);
    cfg::SetStr("player.name", "Commander; of #1 = yes");
    cfg::SetFloat("x.pi", 3.14159274f);
    cfg::Save();

    cfg::SetInt("ui.toggle_key", 1); // must be replaced by the reload
    cfg::Load(path);
    CHECK(cfg::GetInt("ui.toggle_key", 0) == 0x2D);
    CHECK(cfg::GetInt("UI.Toggle_Key", 0) == 0x2D);                 // case-insensitive keys
    CHECK(cfg::GetFloat("ui.scale", 0) == 1.25f);
    CHECK(cfg::GetFloat("x.pi", 0) == 3.14159274f);
    CHECK(cfg::GetBool("sync.enabled", false));
    CHECK(cfg::GetStr("player.name", "") == "Commander; of #1 = yes");
    CHECK(cfg::GetInt("ui.missing", 0) == 7);                        // default recorded by first Get and saved

    // Hand-written file with sections, comments, hex, bad values.
    FILE* f = _wfopen(path.c_str(), L"wb");
    std::fputs("\xEF\xBB\xBF; comment\n# other\nflat = 3\n[ui]\ntoggle_key = 0x70\nscale = abc\n[sync]\nenabled = off\n  spaced key   =   padded value  \n", f);
    std::fclose(f);
    cfg::Load(path);
    CHECK(cfg::GetInt("flat", 0) == 3);
    CHECK(cfg::GetInt("ui.toggle_key", 0) == 0x70);
    CHECK(cfg::GetFloat("ui.scale", 2.0f) == 2.0f);                  // unparsable -> default
    CHECK(!cfg::GetBool("sync.enabled", true));
    CHECK(cfg::GetStr("sync.spaced key", "") == "padded value");
    CHECK(cfg::GetInt(nullptr, 5) == 5);
}

// ---------------------------------------------------------------- log
static void TestLog() {
    std::printf("log\n");
    const std::wstring path = TestDir() + L"log_test.log";
    log::Init(path);
    const uint64_t v0 = log::Version();
    for (int i = 0; i < 4100; ++i) SC_DEBUG("test", "entry %d", i);
    SC_INFO("test", "%s", std::string(5000, 'x').c_str());          // longer than the stack buffer
    CHECK(log::Version() - v0 == 4101);
    auto snap = log::Snapshot();
    CHECK(snap.size() == 4000);
    if (snap.size() == 4000) {
        CHECK(snap.front().text == "entry 101");
        CHECK(snap[3998].text == "entry 4099");
        CHECK(snap.back().text.size() == 5000 && snap.back().level == log::Level::Info && snap.back().channel == "test");
    }
    auto last2 = log::Snapshot(2);
    CHECK(last2.size() == 2 && last2[0].text == "entry 4099");
    log::Shutdown();
    FILE* f = _wfopen(path.c_str(), L"rb");
    CHECK(f != nullptr);
    if (f) {
        std::fseek(f, 0, SEEK_END);
        CHECK(std::ftell(f) > 100000);
        std::fclose(f);
    }
    log::Init(TestDir() + L"core_tests.log");
}

// ---------------------------------------------------------------- memory
static int g_global = 0;

__declspec(noinline) int SigTarget(int a, int b) {
    // Distinctive code: rip-relative global access, calls, odd constants.
    int r = a * 0x1F3D5B7 + b;
    g_global += r ^ 0x5A5A1234;
    if (r & 0x40) r += std::printf("%s", "");
    for (int i = 0; i < b; ++i) r = r * 31 + i * 0x77;
    return r - g_global;
}

static uintptr_t FollowThunk(uintptr_t fn) {
    if (*reinterpret_cast<uint8_t*>(fn) == 0xE9) {                    // incremental-link thunk
        int32_t d;
        std::memcpy(&d, reinterpret_cast<void*>(fn + 1), 4);
        return fn + 5 + d;
    }
    return fn;
}

static void TestMemory() {
    std::printf("memory\n");
    const mem::Module& g = mem::Game();
    CHECK(g.base == reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)));
    CHECK(g.size > 0 && g.timestamp != 0);
    const uintptr_t fn = FollowThunk(reinterpret_cast<uintptr_t>(&SigTarget));
    CHECK(g.textBegin && fn >= g.textBegin && fn < g.textEnd);
    CHECK(g.rdataBegin && g.rdataEnd > g.rdataBegin);
    CHECK(g.dataBegin && reinterpret_cast<uintptr_t>(&g_global) >= g.dataBegin && reinterpret_cast<uintptr_t>(&g_global) < g.dataEnd);

    uint64_t v = 0;
    CHECK(!mem::ReadBytes(0x10, &v, 8));
    CHECK(!mem::Read<uint64_t>(0, v));
    CHECK(mem::ReadOr<uint32_t>(0x20, 77u) == 77u);
    CHECK(!mem::IsReadable(0x10, 4));

    const SIZE_T page = 0x1000;
    auto* ro = static_cast<uint8_t*>(VirtualAlloc(nullptr, page, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    auto* na = static_cast<uint8_t*>(VirtualAlloc(nullptr, page, MEM_COMMIT | MEM_RESERVE, PAGE_NOACCESS));
    auto* rw = static_cast<uint8_t*>(VirtualAlloc(nullptr, page * 2, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    CHECK(ro && na && rw);
    if (!ro || !na || !rw) return;
    ro[5] = 0x42;
    DWORD old;
    VirtualProtect(ro, page, PAGE_READONLY, &old);
    uint8_t b = 0;
    CHECK(mem::Read(reinterpret_cast<uintptr_t>(ro) + 5, b) && b == 0x42);
    CHECK(!mem::Write<uint8_t>(reinterpret_cast<uintptr_t>(ro) + 5, 1));
    CHECK(ro[5] == 0x42);
    CHECK(mem::IsReadable(reinterpret_cast<uintptr_t>(ro), page));
    CHECK(!mem::Read(reinterpret_cast<uintptr_t>(na), b));
    CHECK(!mem::IsReadable(reinterpret_cast<uintptr_t>(na), 1));
    CHECK(mem::Write<uint32_t>(reinterpret_cast<uintptr_t>(rw) + page - 2, 0xA1B2C3D4u)); // spans two pages
    CHECK(mem::ReadOr<uint32_t>(reinterpret_cast<uintptr_t>(rw) + page - 2, 0) == 0xA1B2C3D4u);

    bool sawRw = false;
    mem::ForEachWritableRegion([&](const mem::Region& r) {
        if (reinterpret_cast<uintptr_t>(rw) >= r.base && reinterpret_cast<uintptr_t>(rw) < r.base + r.size) sawRw = true;
        CHECK(reinterpret_cast<uintptr_t>(ro) < r.base || reinterpret_cast<uintptr_t>(ro) >= r.base + r.size);
        return true;
    });
    CHECK(sawRw);
    int visited = 0;
    mem::ForEachWritableRegion([&](const mem::Region&) { return ++visited < 3; });
    CHECK(visited == 3);

    // PatchCode on an execute-read page restores protection and returns the original bytes.
    auto* code = static_cast<uint8_t*>(VirtualAlloc(nullptr, page, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    std::memset(code, 0xC3, page);
    VirtualProtect(code, page, PAGE_EXECUTE_READ, &old);
    const uint8_t patch[] = {0x90, 0x90, 0x90};
    std::vector<uint8_t> orig;
    CHECK(!mem::WriteBytes(reinterpret_cast<uintptr_t>(code), patch, 3));
    CHECK(mem::PatchCode(reinterpret_cast<uintptr_t>(code) + 10, patch, 3, &orig));
    CHECK(orig.size() == 3 && orig[0] == 0xC3 && code[10] == 0x90 && code[12] == 0x90 && code[13] == 0xC3);
    MEMORY_BASIC_INFORMATION mbi;
    VirtualQuery(code, &mbi, sizeof mbi);
    CHECK(mbi.Protect == PAGE_EXECUTE_READ);
    VirtualFree(ro, 0, MEM_RELEASE);
    VirtualFree(na, 0, MEM_RELEASE);
    VirtualFree(rw, 0, MEM_RELEASE);
    VirtualFree(code, 0, MEM_RELEASE);
    CHECK(!mem::PatchCode(reinterpret_cast<uintptr_t>(code), patch, 3)); // released memory
    CHECK(!mem::ReadBytes(reinterpret_cast<uintptr_t>(code), &b, 1));
}

// ---------------------------------------------------------------- sigs
static void WriteText(const std::wstring& path, const std::string& s) {
    FILE* f = _wfopen(path.c_str(), L"wb");
    std::fwrite(s.data(), 1, s.size(), f);
    std::fclose(f);
}

static void TestSigs() {
    std::printf("sigs\n");
    const mem::Module& g = mem::Game();
    const uintptr_t fn = FollowThunk(reinterpret_cast<uintptr_t>(&SigTarget));
    size_t matches = 0;
    const std::string made = sigs::MakeSignature(fn, 64, &matches);
    std::printf("  MakeSignature(SigTarget) = %s  (%zu match)\n", made.c_str(), matches);
    CHECK(!made.empty() && matches == 1);
    mem::Pattern p;
    CHECK(mem::ParsePattern(made, p));
    auto hits = mem::FindAll(p, g.textBegin, g.textEnd);
    CHECK(hits.size() == 1 && !hits.empty() && hits[0] == fn);
    CHECK(sigs::MakeSignature(0x1234).empty());

    // Signatures started at a rip-relative access / call inside SigTarget wildcard the displacement.
    bool sawRip = false, sawCall = false;
    for (uintptr_t ip = fn; ip < fn + 256;) {
        hde64s hs{};
        const unsigned len = hde64_disasm(reinterpret_cast<const void*>(ip), &hs);
        if (!len || (hs.flags & F_ERROR) || hs.opcode == 0xC3) break;
        const bool rip = (hs.flags & F_MODRM) && hs.modrm_mod == 0 && hs.modrm_rm == 5;
        const bool call = hs.opcode == 0xE8;
        if ((rip && !sawRip) || (call && !sawCall)) {
            size_t m = 0;
            const std::string s = sigs::MakeSignature(ip, 64, &m);
            std::printf("  MakeSignature(%s at +0x%llX) = %s  (%zu match)\n", rip ? "rip-relative" : "call",
                        static_cast<unsigned long long>(ip - fn), s.c_str(), m);
            mem::Pattern ps;
            CHECK(mem::ParsePattern(s, ps) && m == 1);
            const size_t immSize = (hs.flags & F_IMM8 ? 1 : 0) + (hs.flags & F_IMM16 ? 2 : 0) + (hs.flags & F_IMM32 ? 4 : 0);
            const size_t dispAt = call ? 1 : len - immSize - 4;
            CHECK(ps.bytes.size() >= dispAt + 4 || ps.bytes.size() <= dispAt);   // trailing wildcards trimmed
            for (size_t i = dispAt; i < dispAt + 4 && i < ps.bytes.size(); ++i) CHECK(ps.bytes[i] == -1);
            CHECK(ps.bytes[0] == *reinterpret_cast<const uint8_t*>(ip));
            auto h = mem::FindAll(ps, g.textBegin, g.textEnd);
            CHECK(h.size() == 1 && !h.empty() && h[0] == ip);
            if (rip) sawRip = true; else sawCall = true;
        }
        ip += len;
    }
    CHECK(sawRip && sawCall);

    // Registry round-trip with patterns built from the test exe's own code.
    const std::wstring path = TestDir() + L"sigs_test.ini";
    char rvaBuf[32];
    std::snprintf(rvaBuf, sizeof rvaBuf, "0x%llX", static_cast<unsigned long long>(fn - g.base));
    std::string ini =
        "; test signatures\n"
        "; second comment line\n"
        "\n"
        "[target_fn]\n"
        "Group = Test\n"
        "desc = \"Function; with a semicolon\"\n"
        "pattern = " + made + "\n"
        "resolve =\n"
        "kind = address ; inline comment\n"
        "required = yes\n"
        "custom_key = keep me\n"
        "\n"
        "[missing_with_manual]\n"
        "pattern = DE AD BE EF 01 02 03 04 05 06 07 08 09 0A\n"
        "rva = " + std::string(rvaBuf) + "\n"
        "required = 1\n"
        "\n"
        "[missing]\n"
        "pattern = DE AD BE EF 01 02 03 04 05 06 07 08 09 0A\n"
        "\n"
        "[ambiguous]\n"
        "pattern = CC CC\n"
        "\n"
        "[value_sig]\n"
        "pattern = " + made + "\n"
        "resolve = u8\n"
        "kind = value\n"
        "\n"
        "[manual_only]\n"
        "resolve = rva\n"
        "rva = " + std::string(rvaBuf) + "\n"
        "\n"
        "[bad_pattern]\n"
        "pattern = 4G\n";
    WriteText(path, ini);

    CHECK(sigs::LoadFile(path));
    CHECK(sigs::CurrentFile() == path);
    CHECK(sigs::All().size() == 7);
    sigs::ResolveAll();
    auto status = [](const char* n) { const sigs::Sig* s = sigs::Find(n); return s ? s->status : sigs::Status::Unresolved; };
    CHECK(status("target_fn") == sigs::Status::Ok);
    CHECK(sigs::Get("TARGET_FN") == fn);
    CHECK(status("missing_with_manual") == sigs::Status::Manual && sigs::Get("missing_with_manual") == fn);
    CHECK(status("missing") == sigs::Status::NotFound && sigs::Get("missing") == 0);
    CHECK(status("ambiguous") == sigs::Status::Ambiguous && sigs::Find("ambiguous")->matches > 1);
    CHECK(status("value_sig") == sigs::Status::Ok && sigs::Get("value_sig") == *reinterpret_cast<uint8_t*>(fn));
    CHECK(status("manual_only") == sigs::Status::Manual && sigs::Get("manual_only") == fn);
    CHECK(status("bad_pattern") == sigs::Status::BadResolve);
    CHECK(sigs::Ok("target_fn") && !sigs::Ok("missing") && !sigs::Ok("nope"));
    CHECK(sigs::AllRequiredOk());
    const sigs::Sig* t = sigs::Find("target_fn");
    CHECK(t && t->group == "Test" && t->desc == "Function; with a semicolon" && t->required && !t->isValue && t->matchAt == fn);
    const uint64_t fp = sigs::Fingerprint();

    const std::wstring path2 = TestDir() + L"sigs_test_saved.ini";
    CHECK(sigs::SaveFile(path2));
    CHECK(sigs::LoadFile(path2));
    CHECK(sigs::All().size() == 7);
    sigs::ResolveAll();
    CHECK(sigs::Fingerprint() == fp);
    t = sigs::Find("target_fn");
    CHECK(t && t->desc == "Function; with a semicolon" && t->required && t->status == sigs::Status::Ok);
    CHECK(sigs::Find("missing_with_manual") && sigs::Find("missing_with_manual")->manualRva == fn - g.base);
    // Unknown keys and the preamble survive a save.
    CHECK(sigs::SaveFile(path2));
    FILE* f = _wfopen(path2.c_str(), L"rb");
    std::string saved;
    if (f) {
        char b[4096];
        size_t n;
        while ((n = std::fread(b, 1, sizeof b, f)) > 0) saved.append(b, n);
        std::fclose(f);
    }
    CHECK(saved.find("custom_key = keep me") != std::string::npos);
    CHECK(saved.find("; second comment line") != std::string::npos);

    // A failing required sig flips AllRequiredOk; fingerprint changes when a result changes.
    sigs::Find("target_fn")->required = true;
    sigs::Find("missing")->required = true;
    CHECK(!sigs::AllRequiredOk());
    sigs::Find("value_sig")->result += 1;
    CHECK(sigs::Fingerprint() != fp);
    CHECK(std::string(sigs::StatusName(sigs::Status::Ambiguous)) == "Ambiguous");
}

// ---------------------------------------------------------------- hooks
using AddFn = int (*)(int, int);
static AddFn g_origAdd = nullptr;
static int g_detourCalls = 0;

__declspec(noinline) int HookTarget(int a, int b) {
    volatile int r = a + b;
    return r * 3 + std::printf("%s", "");
}

static int Detour(int a, int b) {
    ++g_detourCalls;
    return g_origAdd(a, b) + 1000;
}

static void TestHooks() {
    std::printf("hooks\n");
    volatile AddFn call = &HookTarget;
    CHECK(hooks::Init());
    CHECK(hooks::Init());
    CHECK(hooks::Create("add", reinterpret_cast<uintptr_t>(&HookTarget), reinterpret_cast<void*>(&Detour), reinterpret_cast<void**>(&g_origAdd)));
    CHECK(!hooks::Create("add", reinterpret_cast<uintptr_t>(&HookTarget), reinterpret_cast<void*>(&Detour), nullptr));
    CHECK(!hooks::Create("zero", 0, reinterpret_cast<void*>(&Detour), nullptr));
    CHECK(call(1, 2) == 9);
    CHECK(hooks::Enable("add", true));
    CHECK(hooks::Enable("add", true));
    CHECK(call(1, 2) == 1009 && g_detourCalls == 1);
    auto list = hooks::List();
    CHECK(list.size() == 1 && list[0].name == "add" && list[0].enabled);
    hooks::EnableAll(false);
    CHECK(call(1, 2) == 9 && g_detourCalls == 1);
    CHECK(!hooks::Enable("nope", true));
    hooks::EnableAll(true);
    CHECK(call(2, 2) == 1012);
    hooks::Shutdown();
    CHECK(call(2, 2) == 12 && hooks::List().empty());
    CHECK(hooks::Init());   // can initialise again after shutdown
    hooks::Shutdown();
}

// ---------------------------------------------------------------- utils
static void TestUtils() {
    std::printf("utils\n");
    CHECK(Utf8(L"Abé中") == "Ab\xC3\xA9\xE4\xB8\xAD");
    CHECK(Wide("Ab\xC3\xA9\xE4\xB8\xAD") == L"Abé中");
    CHECK(Utf8(L"").empty() && Wide("").empty());
    // Default seed is the standard FNV-64 offset basis (0xcbf29ce484222325).
    CHECK(Fnv1a("", 0) == 0xcbf29ce484222325ull);
    CHECK(Fnv1a("a", 1) == 0xaf63dc4c8601ec8cull);
    CHECK(Fnv1a("a", 1, 0xcbf29ce484222325ull) == 0xaf63dc4c8601ec8cull);
    CHECK(Fnv1a("foobar", 6, 0xcbf29ce484222325ull) == 0x85944171f73967e8ull);
    CHECK(Fnv1a("bar", 3, Fnv1a("foo", 3)) == Fnv1a("foobar", 6));
    const double t0 = NowSeconds();
    Sleep(20);
    const double dt = NowSeconds() - t0;
    CHECK(dt > 0.015 && dt < 1.0);
    const std::wstring& dir = paths::Dir();
    CHECK(!dir.empty() && dir.back() == L'\\');
    CHECK(paths::File(L"x.ini") == dir + L"x.ini");
    paths::SetModule(GetModuleHandleW(nullptr));
    CHECK(paths::Dir().back() == L'\\');
}

int main() {
    log::Init(TestDir() + L"core_tests.log");
    TestUtils();
    TestPatterns();
    TestResolve();
    TestWire();
    TestConfig();
    TestLog();
    TestMemory();
    TestSigs();
    TestHooks();
    log::Shutdown();
    std::printf("\n%d passed, %d failed\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
