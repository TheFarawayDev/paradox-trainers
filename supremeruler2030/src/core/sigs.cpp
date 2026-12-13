// Signature registry: sigs.ini load/save, pattern scan + resolve DSL, fingerprint, signature maker.
#include "core/core.h"
#include "core/sigs_detail.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cerrno>
#include <cstdlib>
#include <map>
#include <mutex>
#include <utility>

#include "../../third_party/minhook/src/hde/hde64.h"

namespace sc::sigs {
namespace {

// ---------------------------------------------------------------- string helpers
std::string_view Trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

std::string Lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool IEquals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
}

struct ILess {
    bool operator()(const std::string& a, const std::string& b) const { return Lower(a) < Lower(b); }
};

// Parses decimal or 0x-hex unsigned integer; the whole string must be consumed.
bool ParseU64(std::string_view s, uint64_t& out) {
    s = Trim(s);
    if (s.empty()) return false;
    std::string tmp(s);
    int base = 10;
    const char* p = tmp.c_str();
    if (tmp.size() > 2 && tmp[0] == '0' && (tmp[1] == 'x' || tmp[1] == 'X')) { base = 16; p += 2; }
    if (!std::isxdigit(static_cast<unsigned char>(*p))) return false;
    char* end = nullptr;
    errno = 0;
    unsigned long long v = std::strtoull(p, &end, base);
    if (errno != 0 || !end || *end != '\0') return false;
    out = v;
    return true;
}

bool ParseBool(std::string_view s, bool& out) {
    std::string l = Lower(Trim(s));
    if (l == "1" || l == "true" || l == "yes" || l == "on") { out = true; return true; }
    if (l == "0" || l == "false" || l == "no" || l == "off" || l.empty()) { out = false; return true; }
    return false;
}

std::vector<std::string_view> Tokens(std::string_view s) {
    std::vector<std::string_view> out;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        size_t j = i;
        while (j < s.size() && !std::isspace(static_cast<unsigned char>(s[j]))) ++j;
        if (j > i) out.push_back(s.substr(i, j - i));
        i = j;
    }
    return out;
}

std::string Hex(uint64_t v) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "0x%llX", static_cast<unsigned long long>(v));
    return buf;
}

// ---------------------------------------------------------------- registry state
std::recursive_mutex g_mutex;
std::vector<Sig>     g_sigs;
std::wstring         g_file;
std::vector<std::string> g_preamble;   // comment lines before the first section, written back verbatim
// Keys we do not interpret, kept per section (in file order) so SaveFile preserves them.
std::map<std::string, std::vector<std::pair<std::string, std::string>>, ILess> g_extra;

bool IsResolved(const Sig& s) { return s.status == Status::Ok || s.status == Status::Manual; }

Sig* FindLocked(std::string_view name) {
    for (Sig& s : g_sigs)
        if (IEquals(s.name, name)) return &s;
    return nullptr;
}

// ---------------------------------------------------------------- INI value encoding
// Value syntax: either "quoted" (supports \" and \\) or bare text where ';' preceded by whitespace
// (or at the start) begins a comment.
std::string ParseValue(std::string_view raw) {
    std::string_view v = Trim(raw);
    if (!v.empty() && v.front() == '"') {
        std::string out;
        for (size_t i = 1; i < v.size(); ++i) {
            const char c = v[i];
            if (c == '\\' && i + 1 < v.size() && (v[i + 1] == '"' || v[i + 1] == '\\')) { out.push_back(v[++i]); continue; }
            if (c == '"') return out;
            out.push_back(c);
        }
        return out; // unterminated: take the rest
    }
    for (size_t i = 0; i < v.size(); ++i) {
        if (v[i] == ';' && (i == 0 || std::isspace(static_cast<unsigned char>(v[i - 1])))) {
            v = v.substr(0, i);
            break;
        }
    }
    return std::string(Trim(v));
}

std::string EncodeValue(const std::string& raw) {
    // Values are single-line; a newline (e.g. pasted into the Offsets page) would split the entry.
    std::string v = raw;
    for (char& c : v)
        if (c == '\r' || c == '\n') c = ' ';
    const bool needQuote = v.find(';') != std::string::npos || (!v.empty() && v.front() == '"') ||
                           (!v.empty() && (std::isspace(static_cast<unsigned char>(v.front())) ||
                                           std::isspace(static_cast<unsigned char>(v.back()))));
    if (!needQuote) return v;
    std::string out = "\"";
    for (char c : v) {
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    out.push_back('"');
    return out;
}

bool ReadWholeFile(const std::wstring& path, std::string& out) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    out.clear();
    char buf[16384];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    const bool ok = !std::ferror(f);
    std::fclose(f);
    if (out.size() >= 3 && static_cast<uint8_t>(out[0]) == 0xEF && static_cast<uint8_t>(out[1]) == 0xBB &&
        static_cast<uint8_t>(out[2]) == 0xBF)
        out.erase(0, 3);
    return ok;
}

// Writes via a temp file + rename so a crash never leaves a half-written file.
bool WriteWholeFile(const std::wstring& path, const std::string& data) {
    // Serialised: two concurrent saves would otherwise share (and interleave into) the same temp file.
    static std::mutex s_writeMutex;
    std::lock_guard lk(s_writeMutex);
    const std::wstring tmp = path + L".tmp";
    FILE* f = _wfopen(tmp.c_str(), L"wb");
    if (!f) return false;
    bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    ok = (std::fclose(f) == 0) && ok;
    if (ok) ok = MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    if (!ok) DeleteFileW(tmp.c_str());
    return ok;
}

void ApplyKey(Sig& s, const std::string& key, const std::string& value, int lineNo,
              std::vector<std::pair<std::string, std::string>>& extra) {
    if (key == "group") s.group = value;
    else if (key == "desc") s.desc = value;
    else if (key == "pattern") s.pattern = value;
    else if (key == "resolve") s.resolve = value;
    else if (key == "kind") {
        const std::string l = Lower(value);
        if (l == "value") s.isValue = true;
        else if (l == "address" || l.empty()) s.isValue = false;
        else SC_WARN("sigs", "[%s] line %d: unknown kind '%s' (expected address|value)", s.name.c_str(), lineNo, value.c_str());
    } else if (key == "required") {
        if (!ParseBool(value, s.required))
            SC_WARN("sigs", "[%s] line %d: bad boolean '%s' for required", s.name.c_str(), lineNo, value.c_str());
    } else if (key == "rva") {
        uint64_t v = 0;
        if (value.empty()) s.manualRva = 0;
        else if (ParseU64(value, v)) s.manualRva = v;
        else SC_WARN("sigs", "[%s] line %d: bad rva '%s'", s.name.c_str(), lineNo, value.c_str());
    } else {
        extra.emplace_back(key, value);
    }
}

// ---------------------------------------------------------------- signature maker helpers
size_t ImmSize(uint32_t flags) {
    size_t n = 0;
    if (flags & F_IMM8) n += 1;
    if (flags & F_IMM16) n += 2;
    if (flags & F_IMM32) n += 4;
    if (flags & F_IMM64) n += 8;
    return n;
}

bool MatchesAt(uintptr_t at, const std::vector<int16_t>& pat) {
    uint8_t buf[256];
    if (pat.size() > sizeof buf || !mem::ReadBytes(at, buf, pat.size())) return false;
    for (size_t i = 0; i < pat.size(); ++i)
        if (pat[i] >= 0 && buf[i] != static_cast<uint8_t>(pat[i])) return false;
    return true;
}

} // namespace

// ---------------------------------------------------------------- resolve DSL
namespace detail {

bool ResolveAt(const std::string& resolve, uintptr_t match, uintptr_t base, uint64_t manualRva, bool isValue,
               uint64_t& out, std::string& err) {
    out = 0;
    err.clear();
    uint64_t cursor = match;
    bool haveValue = false;
    uint64_t value = 0;

    for (std::string_view tokRaw : Tokens(resolve)) {
        const std::string tok = Lower(tokRaw);
        if (haveValue) { err = "step '" + tok + "' after a value read"; return false; }

        if (tok[0] == '+' || tok[0] == '-') {
            uint64_t n = 0;
            if (!ParseU64(std::string_view(tok).substr(1), n)) { err = "bad offset '" + tok + "'"; return false; }
            cursor = tok[0] == '+' ? cursor + n : cursor - n;
        } else if (tok.rfind("rip4", 0) == 0) {
            uint64_t extra = 0;
            if (tok.size() > 4) {
                if (tok[4] != '+' || !ParseU64(std::string_view(tok).substr(5), extra) || extra > 16) {
                    err = "bad step '" + tok + "' (expected rip4 or rip4+K)";
                    return false;
                }
            }
            int32_t disp = 0;
            if (!mem::Read(static_cast<uintptr_t>(cursor), disp)) { err = "rip4: cannot read disp32 at " + Hex(cursor); return false; }
            cursor = cursor + 4 + extra + static_cast<uint64_t>(static_cast<int64_t>(disp));
        } else if (tok == "call") {
            uint8_t op = 0;
            int32_t disp = 0;
            if (!mem::Read(static_cast<uintptr_t>(cursor), op) || !mem::Read(static_cast<uintptr_t>(cursor + 1), disp)) {
                err = "call: cannot read at " + Hex(cursor);
                return false;
            }
            if (op != 0xE8 && op != 0xE9) {
                char b[64];
                std::snprintf(b, sizeof b, "call: expected E8/E9 at %s, found %02X", Hex(cursor).c_str(), op);
                err = b;
                return false;
            }
            cursor = cursor + 5 + static_cast<uint64_t>(static_cast<int64_t>(disp));
        } else if (tok == "deref") {
            uint64_t p = 0;
            if (!mem::Read(static_cast<uintptr_t>(cursor), p)) { err = "deref: cannot read at " + Hex(cursor); return false; }
            cursor = p;
        } else if (tok == "rva") {
            if (manualRva == 0) { err = "rva step but no 'rva' key set"; return false; }
            cursor = base + manualRva;
        } else if (tok == "i8" || tok == "u8" || tok == "i16" || tok == "u16" || tok == "i32" || tok == "u32") {
            if (!isValue) { err = "'" + tok + "' requires kind = value"; return false; }
            const auto at = static_cast<uintptr_t>(cursor);
            bool ok = false;
            if (tok == "i8")       { int8_t v;   ok = mem::Read(at, v); value = static_cast<uint64_t>(static_cast<int64_t>(v)); }
            else if (tok == "u8")  { uint8_t v;  ok = mem::Read(at, v); value = v; }
            else if (tok == "i16") { int16_t v;  ok = mem::Read(at, v); value = static_cast<uint64_t>(static_cast<int64_t>(v)); }
            else if (tok == "u16") { uint16_t v; ok = mem::Read(at, v); value = v; }
            else if (tok == "i32") { int32_t v;  ok = mem::Read(at, v); value = static_cast<uint64_t>(static_cast<int64_t>(v)); }
            else                   { uint32_t v; ok = mem::Read(at, v); value = v; }
            if (!ok) { err = tok + ": cannot read at " + Hex(cursor); return false; }
            haveValue = true;
        } else {
            err = "unknown step '" + std::string(tokRaw) + "'";
            return false;
        }
    }

    if (isValue) {
        if (!haveValue) { err = "kind = value needs an i8/u8/i16/u16/i32/u32 step"; return false; }
        out = value;
        return true;
    }
    if (cursor == 0) { err = "resolved to null"; return false; }
    out = cursor;
    return true;
}

} // namespace detail

// ---------------------------------------------------------------- public API
const char* StatusName(Status s) {
    switch (s) {
    case Status::Unresolved: return "Unresolved";
    case Status::Ok:         return "Ok";
    case Status::NotFound:   return "Not found";
    case Status::Ambiguous:  return "Ambiguous";
    case Status::BadResolve: return "Bad resolve";
    case Status::Manual:     return "Manual";
    }
    return "?";
}

bool LoadFile(const std::wstring& path) {
    std::string text;
    if (!ReadWholeFile(path, text)) {
        SC_ERROR("sigs", "cannot read %s", Utf8(path).c_str());
        return false;
    }

    std::vector<Sig> sigs;
    std::vector<std::string> preamble;
    std::map<std::string, std::vector<std::pair<std::string, std::string>>, ILess> extra;
    Sig* cur = nullptr;
    std::vector<std::pair<std::string, std::string>>* curExtra = nullptr;

    size_t pos = 0;
    int lineNo = 0;
    while (pos <= text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        std::string_view line(text.data() + pos, nl - pos);
        pos = nl + 1;
        ++lineNo;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        const std::string_view t = Trim(line);
        if (t.empty()) continue;
        if (t.front() == ';' || t.front() == '#') {
            if (sigs.empty()) preamble.emplace_back(t);
            continue;
        }
        if (t.front() == '[') {
            const size_t close = t.find(']');
            const std::string name(close == std::string_view::npos ? std::string_view{} : Trim(t.substr(1, close - 1)));
            if (name.empty()) {
                SC_WARN("sigs", "line %d: bad section header", lineNo);
                cur = nullptr;
                continue;
            }
            auto dup = std::find_if(sigs.begin(), sigs.end(), [&](const Sig& s) { return IEquals(s.name, name); });
            if (dup != sigs.end()) {
                SC_WARN("sigs", "line %d: duplicate signature [%s], later definition wins", lineNo, name.c_str());
                sigs.erase(dup);
            }
            sigs.emplace_back();
            cur = &sigs.back();
            cur->name = name;
            curExtra = &extra[name];
            curExtra->clear();
            continue;
        }
        const size_t eq = t.find('=');
        if (eq == std::string_view::npos) {
            SC_WARN("sigs", "line %d: expected 'key = value'", lineNo);
            continue;
        }
        if (!cur) {
            SC_WARN("sigs", "line %d: key outside of a [section] ignored", lineNo);
            continue;
        }
        const std::string key = Lower(Trim(t.substr(0, eq)));
        ApplyKey(*cur, key, ParseValue(t.substr(eq + 1)), lineNo, *curExtra);
    }

    std::lock_guard lk(g_mutex);
    g_sigs = std::move(sigs);
    g_preamble = std::move(preamble);
    g_extra = std::move(extra);
    g_file = path;
    SC_INFO("sigs", "loaded %zu signatures from %s", g_sigs.size(), Utf8(path).c_str());
    return true;
}

bool SaveFile(const std::wstring& path) {
    std::string out;
    {
        std::lock_guard lk(g_mutex);
        if (g_preamble.empty()) {
            out += "; Paradox signatures for Supreme Ruler 2030.\n"
                   "; pattern = IDA-style bytes ('?' = wildcard), matched in the game's .text section.\n"
                   "; resolve = steps: +N -N rip4 rip4+K call deref i8 u8 i16 u16 i32 u32 rva\n"
                   "; kind = address | value; rva = manual RVA override used when the pattern fails.\n";
        } else {
            for (const std::string& l : g_preamble) out += l + "\n";
        }
        for (const Sig& s : g_sigs) {
            auto line = [&out](std::string_view key, const std::string& value) {
                out.append(key);
                for (size_t pad = key.size(); pad < 8; ++pad) out.push_back(' ');
                out += value.empty() ? " =\n" : " = " + EncodeValue(value) + "\n";
            };
            out += "\n[" + s.name + "]\n";
            line("group", s.group);
            line("desc", s.desc);
            line("pattern", s.pattern);
            line("resolve", s.resolve);
            line("kind", s.isValue ? "value" : "address");
            line("required", s.required ? "1" : "0");
            if (s.manualRva) line("rva", Hex(s.manualRva));
            auto it = g_extra.find(s.name);
            if (it != g_extra.end())
                for (const auto& [k, v] : it->second) line(k, v);
        }
    }
    if (!WriteWholeFile(path, out)) {
        SC_ERROR("sigs", "cannot write %s", Utf8(path).c_str());
        return false;
    }
    std::lock_guard lk(g_mutex);
    g_file = path;
    SC_INFO("sigs", "saved signatures to %s", Utf8(path).c_str());
    return true;
}

const std::wstring& CurrentFile() {
    std::lock_guard lk(g_mutex);
    return g_file;
}

bool Resolve(Sig& s) {
    const double t0 = NowSeconds();
    s.status = Status::Unresolved;
    s.result = 0;
    s.matchAt = 0;
    s.matches = 0;
    s.error.clear();

    const mem::Module& g = mem::Game();
    bool usesRva = false;
    for (std::string_view tok : Tokens(s.resolve))
        if (IEquals(tok, "rva")) usesRva = true;

    Status st = Status::Unresolved;
    std::string err;
    uintptr_t match = 0;
    uint64_t result = 0;

    if (!g.base || !g.textBegin) {
        st = Status::BadResolve;
        err = "game module not parsed";
    } else {
        if (!Trim(s.pattern).empty()) {
            mem::Pattern p;
            if (!mem::ParsePattern(s.pattern, p)) {
                st = Status::BadResolve;
                err = "invalid pattern";
            } else {
                const auto hits = mem::FindAll(p, g.textBegin, g.textEnd, 64);
                s.matches = hits.size();
                if (!hits.empty()) s.matchAt = hits.front();
                if (hits.empty()) { st = Status::NotFound; err = "pattern not found"; }
                else if (hits.size() > 1) { st = Status::Ambiguous; err = std::to_string(hits.size()) + (hits.size() >= 64 ? "+" : "") + " matches"; }
                else match = hits.front();
            }
        } else if (!usesRva) {
            st = Status::NotFound;
            err = "no pattern";
        }

        if (usesRva) {
            // Explicit 'rva' step: the match (if any) is ignored by the DSL.
            std::string dslErr;
            if (detail::ResolveAt(s.resolve, match, g.base, s.manualRva, s.isValue, result, dslErr)) {
                st = Status::Manual;
                err.clear();
            } else {
                st = Status::BadResolve;
                err = std::move(dslErr);
            }
        } else if (match) {
            if (detail::ResolveAt(s.resolve, match, g.base, s.manualRva, s.isValue, result, err)) st = Status::Ok;
            else st = Status::BadResolve;
        }

        // Manual override when the pattern route failed (not when the DSL itself uses the rva).
        if (!usesRva && st != Status::Ok && st != Status::Manual && s.manualRva) {
            result = s.isValue ? s.manualRva : g.base + s.manualRva;
            err = "pattern: " + err + "; using manual rva";
            st = Status::Manual;
        }
    }

    s.status = st;
    s.result = (st == Status::Ok || st == Status::Manual) ? result : 0;
    s.error = std::move(err);
    s.resolveMs = (NowSeconds() - t0) * 1000.0;
    return IsResolved(s);
}

void ResolveAll() {
    // Resolve a copy without holding the lock (scans can take a while), then publish results.
    std::vector<Sig> work;
    {
        std::lock_guard lk(g_mutex);
        work = g_sigs;
    }
    const double t0 = NowSeconds();
    size_t ok = 0, manual = 0, failed = 0, requiredFailed = 0;
    for (Sig& s : work) {
        Resolve(s);
        if (s.status == Status::Ok) ++ok;
        else if (s.status == Status::Manual) ++manual;
        else {
            ++failed;
            if (s.required) ++requiredFailed;
        }
        if (IsResolved(s)) {
            SC_DEBUG("sigs", "%-28s %-7s %s%s%s", s.name.c_str(), StatusName(s.status), Hex(s.result).c_str(),
                     s.error.empty() ? "" : "  ", s.error.c_str());
        } else if (s.required) {
            SC_ERROR("sigs", "%s: %s (%s)", s.name.c_str(), StatusName(s.status), s.error.c_str());
        } else {
            SC_WARN("sigs", "%s: %s (%s)", s.name.c_str(), StatusName(s.status), s.error.c_str());
        }
    }
    {
        std::lock_guard lk(g_mutex);
        for (const Sig& r : work) {
            Sig* dst = FindLocked(r.name);
            // Skip if the sig was reloaded/edited while we scanned: the result belongs to the old definition.
            if (!dst || dst->pattern != r.pattern || dst->resolve != r.resolve || dst->isValue != r.isValue ||
                dst->manualRva != r.manualRva)
                continue;
            dst->status = r.status;
            dst->result = r.result;
            dst->matchAt = r.matchAt;
            dst->matches = r.matches;
            dst->error = r.error;
            dst->resolveMs = r.resolveMs;
        }
    }
    SC_INFO("sigs", "resolved %zu signatures in %.1f ms: %zu ok, %zu manual, %zu failed (%zu required)", work.size(),
            (NowSeconds() - t0) * 1000.0, ok, manual, failed, requiredFailed);
}

std::vector<Sig>& All() { return g_sigs; }

Sig* Find(std::string_view name) {
    std::lock_guard lk(g_mutex);
    return FindLocked(name);
}

uint64_t Get(std::string_view name) {
    std::lock_guard lk(g_mutex);
    const Sig* s = FindLocked(name);
    return s && IsResolved(*s) ? s->result : 0;
}

bool Ok(std::string_view name) {
    std::lock_guard lk(g_mutex);
    const Sig* s = FindLocked(name);
    return s && IsResolved(*s);
}

bool AllRequiredOk() {
    std::lock_guard lk(g_mutex);
    for (const Sig& s : g_sigs)
        if (s.required && !IsResolved(s)) return false;
    return true;
}

uint64_t Fingerprint() {
    std::vector<std::pair<std::string, uint64_t>> items;
    {
        std::lock_guard lk(g_mutex);
        const mem::Module& g = mem::Game();
        const auto inModule = [&g](uint64_t a) { return g.base && a >= g.base && a < g.base + g.size; };
        for (const Sig& s : g_sigs) {
            if (!IsResolved(s)) continue;
            uint64_t v;
            if (s.isValue) v = s.result;
            else if (inModule(s.result)) v = s.result - g.base;
            // Address outside the image (e.g. 'deref' into the heap) differs per process: hash the
            // build-stable match RVA instead, tagged so it cannot collide with an in-image RVA.
            else v = (1ull << 63) | (inModule(s.matchAt) ? s.matchAt - g.base : 0);
            items.emplace_back(Lower(s.name), v);
        }
    }
    std::sort(items.begin(), items.end());   // order-independent of the file layout
    uint64_t h = Fnv1a(nullptr, 0);
    for (const auto& [name, v] : items) {
        h = Fnv1a(name.data(), name.size(), h);
        const uint8_t sep = 0;
        h = Fnv1a(&sep, 1, h);
        h = Fnv1a(&v, sizeof v, h);
    }
    return h;
}

std::string MakeSignature(uintptr_t at, size_t maxLen, size_t* matchesOut) {
    if (matchesOut) *matchesOut = 0;
    const mem::Module& g = mem::Game();
    if (!g.textBegin || at < g.textBegin || at >= g.textEnd) return {};
    if (maxLen == 0) maxLen = 64;
    if (maxLen > 256) maxLen = 256;

    constexpr size_t kCandCap = 4096;
    std::vector<int16_t> pat;
    std::vector<uintptr_t> cands;
    bool candsComplete = false;   // cands holds every match of the current prefix
    size_t count = 0;
    uintptr_t cur = at;

    while (pat.size() < maxLen && cur < g.textEnd) {
        uint8_t buf[32] = {};
        const size_t avail = std::min<size_t>(sizeof buf, g.textEnd - cur);
        if (!mem::ReadBytes(cur, buf, avail)) break;
        hde64s hs{};
        size_t len = hde64_disasm(buf, &hs);
        const bool bad = (hs.flags & F_ERROR) || len == 0 || len > avail;
        if (bad) len = 1;

        int16_t ins[32];
        for (size_t i = 0; i < len; ++i) ins[i] = buf[i];
        if (!bad) {
            const size_t imm = ImmSize(hs.flags);
            // rip-relative memory operand: disp32 sits right before the immediate.
            if ((hs.flags & F_MODRM) && (hs.flags & F_DISP32) && hs.modrm_mod == 0 && hs.modrm_rm == 5 && len >= imm + 4) {
                for (size_t i = len - imm - 4; i < len - imm; ++i) ins[i] = -1;
            }
            // rel32 branch/call targets and absolute 64-bit immediates move between builds.
            if (((hs.flags & F_RELATIVE) && (hs.flags & F_IMM32) && len >= 4) || ((hs.flags & F_IMM64) && len >= 8)) {
                const size_t w = (hs.flags & F_IMM64) ? 8 : 4;
                for (size_t i = len - w; i < len; ++i) ins[i] = -1;
            }
        }
        for (size_t i = 0; i < len && pat.size() < maxLen; ++i) pat.push_back(ins[i]);
        cur += len;

        if (std::none_of(pat.begin(), pat.end(), [](int16_t b) { return b >= 0; })) continue;
        if (candsComplete) {
            std::erase_if(cands, [&](uintptr_t c) { return c + pat.size() > g.textEnd || !MatchesAt(c, pat); });
        } else {
            cands = mem::FindAll(mem::Pattern{pat}, g.textBegin, g.textEnd, kCandCap);
            candsComplete = cands.size() < kCandCap;
        }
        count = cands.size();
        if (candsComplete && count <= 1) break;
    }

    while (!pat.empty() && pat.back() < 0) pat.pop_back();
    std::string out;
    char tmp[4];
    for (size_t i = 0; i < pat.size(); ++i) {
        if (i) out.push_back(' ');
        if (pat[i] < 0) out.push_back('?');
        else { std::snprintf(tmp, sizeof tmp, "%02X", static_cast<unsigned>(pat[i])); out += tmp; }
    }
    if (matchesOut) *matchesOut = count;
    return out;
}

} // namespace sc::sigs
