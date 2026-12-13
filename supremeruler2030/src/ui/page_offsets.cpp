// Tools > Offsets: signature status, per-signature editor/tester and a signature maker.
// This is the page users rely on after a game patch, so every step of fixing a signature
// (see the matches, see the bytes, try a new pattern, apply, save) happens here.
// Built on the widget kit (docs/UI_KIT.md).
#include "ui/ui.h"
#include "core/core.h"
#include "imgui_internal.h"

#include <windows.h>
#include <shellapi.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#pragma comment(lib, "shell32.lib")

namespace sc::ui {
namespace {

using sigs::Sig;
using sigs::Status;

ImVec4 Alpha(ImVec4 c, float a) { c.w *= a; return c; }
ImU32 Col(ImVec4 c) { return ImGui::GetColorU32(c); }

// ------------------------------------------------------------------ helpers
int StatusRank(Status s) {
    switch (s) {
    case Status::NotFound:
    case Status::BadResolve: return 0;
    case Status::Ambiguous: return 1;
    case Status::Unresolved: return 2;
    case Status::Manual: return 3;
    case Status::Ok: return 4;
    }
    return 2;
}

ImVec4 StatusColor(Status s) {
    switch (s) {
    case Status::Ok: return theme::Good();
    case Status::Manual: return theme::Info();
    case Status::Ambiguous: return theme::Warn();
    case Status::NotFound:
    case Status::BadResolve: return theme::Bad();
    case Status::Unresolved: break;
    }
    return theme::TextMuted();
}

const char* StatusLabel(Status s) {
    switch (s) {
    case Status::Ok: return "Ok";
    case Status::Manual: return "Manual";
    case Status::Ambiguous: return "Ambiguous";
    case Status::NotFound: return "Not found";
    case Status::BadResolve: return "Bad resolve";
    case Status::Unresolved: break;
    }
    return "Pending";
}

bool Resolved(const Sig& s) { return s.status == Status::Ok || s.status == Status::Manual; }
bool IsProblem(const Sig& s) { return !Resolved(s); }

bool InImage(uint64_t a) {
    const mem::Module& m = mem::Game();
    return m.base && a >= m.base && a < m.base + m.size;
}

std::string Addr(uint64_t a) {
    if (InImage(a)) return "exe+" + w::Hex(a - mem::Game().base);
    return w::Hex(a);
}

std::string ResultText(const Sig& s) {
    if (!Resolved(s) && s.result == 0) return "-";
    if (s.isValue) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "0x%llX (%lld)", static_cast<unsigned long long>(s.result), static_cast<long long>(s.result));
        return buf;
    }
    return Addr(s.result);
}

struct Range { uintptr_t begin, end; };
Range CodeRange() {
    const mem::Module& m = mem::Game();
    if (m.textBegin && m.textEnd > m.textBegin) return {m.textBegin, m.textEnd};
    return {m.base, m.base + m.size};
}

std::string FormatBuild(uint32_t ts) {
    if (ts == 0) return "unknown";
    const std::time_t t = static_cast<std::time_t>(ts);
    std::tm tmv{};
    if (gmtime_s(&tmv, &t) != 0) return "unknown";
    char buf[48];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M UTC", &tmv);
    return buf;
}

bool ContainsNoCase(const std::string& hay, const char* needle) {
    if (!*needle) return true;
    const size_t n = std::strlen(needle);
    for (size_t i = 0; i + n <= hay.size(); ++i) {
        size_t j = 0;
        while (j < n && std::tolower(static_cast<unsigned char>(hay[i + j])) == std::tolower(static_cast<unsigned char>(needle[j]))) ++j;
        if (j == n) return true;
    }
    return false;
}

void CopyStr(char* dst, size_t n, const std::string& src) {
    std::snprintf(dst, n, "%s", src.c_str());
}

// "exe+0x1A2B", "SupremeRuler2030.exe+1A2B", "0x7FF6...", "1A2B" (values below the image size are RVAs).
bool ParseAddress(const char* text, uintptr_t& out, bool& isRva) {
    std::string s;
    for (const char* p = text; *p; ++p)
        if (!std::isspace(static_cast<unsigned char>(*p)) && *p != '"' && *p != '\'') s.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(*p))));
    if (s.empty()) return false;
    const mem::Module& m = mem::Game();
    bool rva = false;
    const size_t plus = s.find('+');
    if (plus != std::string::npos) {
        const std::string mod = s.substr(0, plus);
        if (mod != "exe" && mod != "supremeruler2030.exe" && mod != "base") return false;
        s = s.substr(plus + 1);
        rva = true;
    }
    if (s.rfind("0x", 0) == 0) s = s.substr(2);
    if (s.empty() || s.size() > 16) return false;
    for (char c : s)
        if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
    const uint64_t v = std::strtoull(s.c_str(), nullptr, 16);
    if (!rva && m.base && v < m.size) rva = true;
    if (rva && !m.base) return false;
    out = rva ? static_cast<uintptr_t>(m.base + v) : static_cast<uintptr_t>(v);
    isRva = rva;
    return true;
}

bool ParseHexValue(const char* text, uint64_t& out) {
    std::string s;
    for (const char* p = text; *p; ++p)
        if (!std::isspace(static_cast<unsigned char>(*p))) s.push_back(*p);
    if (s.empty()) { out = 0; return true; }
    if (s.rfind("0x", 0) == 0 || s.rfind("0X", 0) == 0) s = s.substr(2);
    if (s.empty() || s.size() > 16) return false;
    for (char c : s)
        if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
    out = std::strtoull(s.c_str(), nullptr, 16);
    return true;
}

// Where the first operand-reading step of a resolve expression looks, relative to the match.
struct OperandSpan { bool ok = false; int64_t offset = 0; int len = 0; };
OperandSpan FirstOperand(const std::string& resolve) {
    OperandSpan o;
    int64_t cursor = 0;
    size_t i = 0;
    while (i < resolve.size()) {
        while (i < resolve.size() && std::isspace(static_cast<unsigned char>(resolve[i]))) ++i;
        size_t j = i;
        while (j < resolve.size() && !std::isspace(static_cast<unsigned char>(resolve[j]))) ++j;
        if (j == i) break;
        std::string tok = resolve.substr(i, j - i);
        for (char& c : tok) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        i = j;
        if (tok[0] == '+' || tok[0] == '-') {
            cursor += std::strtoll(tok.c_str(), nullptr, 0);
            continue;
        }
        if (tok.rfind("rip4", 0) == 0 || tok == "i32" || tok == "u32") o = {true, cursor, 4};
        else if (tok == "call") o = {true, cursor, 5};
        else if (tok == "i16" || tok == "u16") o = {true, cursor, 2};
        else if (tok == "i8" || tok == "u8") o = {true, cursor, 1};
        else if (tok == "deref") o = {true, cursor, 8};
        break;
    }
    return o;
}

// Recognises common x64 instruction forms at 'at' and proposes a resolve expression.
struct ResolveHint {
    bool        ok = false;
    std::string resolve;
    bool        isValue = false;
    std::string what;
    uint64_t    result = 0;
};
ResolveHint SuggestResolve(uintptr_t at) {
    ResolveHint h;
    uint8_t b[16];
    if (!mem::ReadBytes(at, b, sizeof(b))) return h;
    int i = 0;
    bool opsize = false;
    while (i < 3 && (b[i] == 0x66 || b[i] == 0xF2 || b[i] == 0xF3)) { opsize = opsize || b[i] == 0x66; ++i; }
    if ((b[i] & 0xF0) == 0x40) ++i;   // REX
    char buf[64];
    auto prefix = [&](int off) { return off ? "+" + std::to_string(off) + " " : std::string(); };
    if (b[i] == 0xE8 || b[i] == 0xE9) {
        int32_t d;
        std::memcpy(&d, &b[i + 1], 4);
        h = {true, prefix(i) + "call", false, b[i] == 0xE8 ? "call target" : "jump target", at + i + 5 + static_cast<int64_t>(d)};
        return h;
    }
    int imm = 0;
    uint8_t op = b[i];
    if (op == 0x0F) {
        const uint8_t op2 = b[i + 1];
        i += 2;
        if ((op2 & 0xF0) == 0x80) {   // jcc rel32
            int32_t d;
            std::memcpy(&d, &b[i], 4);
            h = {true, "+" + std::to_string(i) + " rip4", false, "branch target", at + i + 4 + static_cast<int64_t>(d)};
            return h;
        }
        static constexpr uint8_t kTwoByte[] = {0x10, 0x11, 0x28, 0x29, 0x2E, 0x2F, 0x58, 0x59, 0x5C, 0x5E, 0x6E, 0x7E, 0xAF, 0xB6, 0xB7, 0xBE, 0xBF, 0xD6};
        if (std::find(std::begin(kTwoByte), std::end(kTwoByte), op2) == std::end(kTwoByte)) return h;
    } else {
        static constexpr uint8_t kOneByte[] = {0x00, 0x01, 0x02, 0x03, 0x08, 0x09, 0x0A, 0x0B, 0x20, 0x21, 0x22, 0x23, 0x28, 0x29, 0x2A, 0x2B,
                                               0x30, 0x31, 0x32, 0x33, 0x38, 0x39, 0x3A, 0x3B, 0x63, 0x69, 0x6B, 0x80, 0x81, 0x83, 0x84, 0x85,
                                               0x86, 0x87, 0x88, 0x89, 0x8A, 0x8B, 0x8D, 0xC6, 0xC7, 0xF6, 0xF7, 0xFF, 0xD9, 0xDD};
        if (std::find(std::begin(kOneByte), std::end(kOneByte), op) == std::end(kOneByte)) return h;
        ++i;
        const int reg = (b[i] >> 3) & 7;
        if (op == 0x80 || op == 0x83 || op == 0xC6 || op == 0x6B) imm = 1;
        else if (op == 0x81 || op == 0xC7 || op == 0x69) imm = opsize ? 2 : 4;
        else if (op == 0xF6 && reg == 0) imm = 1;
        else if (op == 0xF7 && reg == 0) imm = opsize ? 2 : 4;
    }
    const uint8_t modrm = b[i++];
    const int mod = modrm >> 6, rm = modrm & 7;
    if (mod == 0 && rm == 5) {
        int32_t d;
        std::memcpy(&d, &b[i], 4);
        std::snprintf(buf, sizeof(buf), "+%d rip4", i);
        h.resolve = buf;
        if (imm) h.resolve += "+" + std::to_string(imm);
        h = {true, h.resolve, false, op == 0x8D ? "address loaded by lea" : "global variable", at + i + 4 + imm + static_cast<int64_t>(d)};
        return h;
    }
    if (mod == 3) return h;
    if (rm == 4) {
        const uint8_t sib = b[i++];
        if (mod == 0 && (sib & 7) == 5) return h;   // absolute disp32, unusual in x64 code
    }
    if (mod == 1) {
        h = {true, "+" + std::to_string(i) + " i8", true, "field offset (8-bit displacement)", static_cast<uint64_t>(static_cast<int64_t>(static_cast<int8_t>(b[i])))};
        return h;
    }
    if (mod == 2) {
        int32_t d;
        std::memcpy(&d, &b[i], 4);
        h = {true, "+" + std::to_string(i) + " i32", true, "field offset (32-bit displacement)", static_cast<uint64_t>(static_cast<int64_t>(d))};
        return h;
    }
    return h;
}

// ------------------------------------------------------------------ kit-based helpers
float TextW(ImFont* f, const char* b, const char* e = nullptr) {
    return f->CalcTextSizeA(f->FontSize * ImGui::GetIO().FontGlobalScale, FLT_MAX, 0.0f, b, e).x;
}
ImFont* Mono() { return theme::F().mono ? theme::F().mono : ImGui::GetFont(); }
ImFont* Body() { return theme::F().body ? theme::F().body : ImGui::GetFont(); }

// The font's own ellipsis glyph (the same one the kit and ImGui use), as UTF-8.
std::string Ellipsis(ImFont* f) {
    if (f->EllipsisCharCount == 1 && f->EllipsisChar) {
        char buf[5] = {};
        ImTextCharToUtf8(buf, f->EllipsisChar);
        return buf;
    }
    return "...";
}

bool IsCont(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }

// Shortens text to maxW as "head...tail" (paths and addresses: both ends matter).
std::string FitMiddle(ImFont* f, const std::string& s, float maxW) {
    if (maxW <= 0.0f || TextW(f, s.c_str()) <= maxW) return s;
    const std::string ell = Ellipsis(f);
    const float budget = maxW - TextW(f, ell.c_str());
    const size_t len = s.size();
    size_t head = 0, tail = 0;
    bool growTail = true;
    for (int guard = 0; guard < 4096 && head + tail < len; ++guard, growTail = !growTail) {
        size_t nh = head, nt = tail;
        if (growTail) {
            do ++nt; while (nt < len - head && IsCont(s[len - nt]));
        } else {
            do ++nh; while (nh < len - tail && IsCont(s[nh]));
        }
        if (TextW(f, s.c_str(), s.c_str() + nh) + TextW(f, s.c_str() + len - nt, s.c_str() + len) > budget) break;
        head = nh;
        tail = nt;
    }
    return s.substr(0, head) + ell + s.substr(len - tail);
}

// Read-only "label  value" row on the form label column. Long values are shortened in the middle
// and stop one gap short of the card edge; hover shows the full value, a click copies it.
void InfoRow(const char* key, const std::string& value, ImVec4 color = ImVec4(0, 0, 0, 0)) {
    ImFont* kf = Body();
    ImFont* vf = Mono();
    const float gs = ImGui::GetIO().FontGlobalScale;
    const float kpx = kf->FontSize * gs, vpx = vf->FontSize * gs;
    const float rowH = w::Px(w::tok::kSpace6);
    const float availW = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float keyW = std::min(w::LabelW(), std::floor(availW * 0.3f));
    const float valueW = std::max(0.0f, availW - keyW - w::Gap());

    ImGui::PushID(key);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##row", ImVec2(availW, rowH));
    const bool hov = ImGui::IsItemHovered();
    const bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
    ImGui::PopID();
    w::VSpace(w::Px(w::tok::kSpace1));

    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (hov) dl->AddRectFilled(p, ImVec2(p.x + availW, p.y + rowH), Col(Alpha(theme::Surface2(), 0.8f)), w::RadiusSm());
    const float ky = std::floor(p.y + (rowH - kpx) * 0.5f);
    dl->AddText(kf, kpx, ImVec2(p.x, ky), Col(theme::TextMuted()), key);
    const std::string shown = FitMiddle(vf, value, valueW);
    const float vy = std::round(ky + kf->Ascent * kpx / kf->FontSize - vf->Ascent * vpx / vf->FontSize);
    dl->AddText(vf, vpx, ImVec2(p.x + keyW, vy), Col(color.w > 0.0f ? color : theme::Text()), shown.c_str());
    if (hov) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (shown != value) ImGui::SetTooltip("%s\nClick to copy", value.c_str());
        else ImGui::SetTooltip("Click to copy");
    }
    if (clicked) {
        ImGui::SetClipboardText(value.c_str());
        Toast(ToastKind::Info, "Copied %s", key);
    }
}

// Body-size paragraph that wraps at the card edge (muted unless a colour is given).
void Paragraph(const char* text, ImVec4 color = ImVec4(0, 0, 0, 0)) {
    ImGui::PushStyleColor(ImGuiCol_Text, color.w > 0.0f ? color : theme::TextMuted());
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

// Small note placed under a form row, starting at the value column.
void FormNote(float valueX, const char* text, ImVec4 color) {
    ImGui::SetCursorPosX(valueX);
    ImGui::PushFont(theme::F().small);
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

// Single-line text input in the mono font, ControlH tall like every other control.
bool InputMono(const char* id, const char* hint, char* buf, size_t size, ImGuiInputTextFlags flags = 0) {
    ImGui::PushFont(Mono());
    const float fy = std::max(0.0f, std::floor((w::ControlH() - ImGui::GetFontSize()) * 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, fy));
    const bool r = ImGui::InputTextWithHint(id, hint, buf, size, flags);
    ImGui::PopStyleVar();
    ImGui::PopFont();
    return r;
}

// Numbered list: accent number, then the step text wrapped at the card edge with a hanging indent.
void NumberedSteps(const char* const* steps, int n) {
    const float x0 = ImGui::GetCursorPosX();
    const float indent = w::Px(w::tok::kSpace6);
    for (int i = 0; i < n; ++i) {
        ImGui::SetCursorPosX(x0);
        ImGui::PushStyleColor(ImGuiCol_Text, theme::Accent());
        ImGui::Text("%d", i + 1);
        ImGui::PopStyleColor();
        ImGui::SameLine(0.0f, 0.0f);
        ImGui::SetCursorPosX(x0 + indent);
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(steps[i]);
        ImGui::PopTextWrapPos();
    }
}

// Wrapped text inside a dense kit table cell, on the same first-line baseline as CellText /
// CellMono. Used where the column is too narrow for the whole text (nothing is cut off).
void CellWrapped(const char* text, bool mono = false, ImVec4 color = ImVec4(0, 0, 0, 0)) {
    const float lineH = w::Px(28) - w::Px(w::tok::kSpace1) * 2.0f;   // kit dense row: 28 tall, 4 cell padding
    const float bodyY = std::floor((lineH - ImGui::GetFontSize()) * 0.5f);
    if (mono) {
        ImFont* b = Body();
        ImFont* m = Mono();
        const float gs = ImGui::GetIO().FontGlobalScale;
        const float bpx = b->FontSize * gs, mpx = m->FontSize * gs;
        // Same baseline as the body text of the row.
        const float y = std::round(bodyY + b->Ascent * bpx / b->FontSize - m->Ascent * mpx / m->FontSize);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + y);
        ImGui::PushFont(m);
        Paragraph(text, color.w > 0.0f ? color : theme::Text());
        ImGui::PopFont();
        return;
    }
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + bodyY);
    Paragraph(text, color);
}

// Title row whose right side shows or hides the card body. Returns the open state.
bool DisclosureHeader(const char* title, const char* hint, bool* open) {
    w::BeginCardHeader(title, hint);
    w::CardHeaderRight();
    if (w::Button(*open ? "Hide" : "Show", w::ButtonKind::Ghost)) *open = !*open;
    w::EndCardHeader();
    return *open;
}

// Width-aware flow: true when an item of width wdt still fits on the current line after SameRow.
bool FitsOnLine(float wdt) {
    const float right = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
    return ImGui::GetItemRectMax().x + w::GapSm() + wdt <= right;
}

// ------------------------------------------------------------------ hex dump
// Hex dump around 'focus' (16 bytes per row, 8 in narrow cards). Pattern bytes at patAt are tinted
// (red where they do not match memory), wildcards lightly tinted, and the operand the resolve reads
// is underlined.
void HexDump(uintptr_t focus, int minBytes, const std::vector<int16_t>* pattern, uintptr_t patAt, uintptr_t opAt, int opLen) {
    ImGui::PushFont(Mono());
    const float cw = ImGui::CalcTextSize("0").x;
    const float textH = ImGui::GetTextLineHeight();
    const float lh = textH + w::Px(w::tok::kSpace1);
    const float ty = std::floor((lh - textH) * 0.5f);
    const float avail = ImGui::GetContentRegionAvail().x;
    const float addrW = cw * 16.0f;
    const int perRow = avail >= addrW + cw * (16 * 3 + 1) ? 16 : 8;
    const float bytesW = cw * static_cast<float>(perRow * 3 + (perRow > 8 ? 1 : 0));
    const bool ascii = avail >= addrW + bytesW + cw * static_cast<float>(perRow + 2);
    const uintptr_t start = focus & ~static_cast<uintptr_t>(perRow - 1);
    const int rows = static_cast<int>((focus - start + static_cast<uintptr_t>(minBytes) + static_cast<uintptr_t>(perRow) - 1) /
                                      static_cast<uintptr_t>(perRow));
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 cText = Col(theme::Text()), cMuted = Col(theme::TextMuted()), cAccent = Col(theme::Accent());
    const float radius = w::RadiusSm() * 0.5f;

    for (int r = 0; r < rows; ++r) {
        const uintptr_t rowAddr = start + static_cast<uintptr_t>(r * perRow);
        uint8_t bytes[16] = {};
        bool valid[16] = {};
        if (mem::ReadBytes(rowAddr, bytes, static_cast<size_t>(perRow))) {
            std::fill(std::begin(valid), std::begin(valid) + perRow, true);
        } else {
            for (int j = 0; j < perRow; ++j) valid[j] = mem::ReadBytes(rowAddr + static_cast<uintptr_t>(j), &bytes[j], 1);
        }
        const float y = origin.y + static_cast<float>(r) * lh;
        const std::string a = Addr(rowAddr);
        dl->AddText(ImVec2(origin.x, y + ty), cMuted, a.c_str());
        for (int j = 0; j < perRow; ++j) {
            const uintptr_t at = rowAddr + static_cast<uintptr_t>(j);
            const float x = origin.x + addrW + cw * static_cast<float>(j * 3 + (j >= 8 ? 1 : 0));
            ImU32 tc = at < focus ? cMuted : cText;
            if (pattern && at >= patAt && at < patAt + pattern->size()) {
                const int16_t pb = (*pattern)[at - patAt];
                ImVec4 bg;
                if (pb < 0) {
                    bg = Alpha(theme::Accent(), 0.10f);
                    tc = Col(Alpha(theme::Accent(), 0.75f));
                } else if (valid[j] && bytes[j] == static_cast<uint8_t>(pb)) {
                    bg = Alpha(theme::Accent(), 0.22f);
                    tc = cAccent;
                } else {
                    bg = Alpha(theme::Bad(), 0.25f);
                    tc = Col(theme::Bad());
                }
                dl->AddRectFilled(ImVec2(x - cw * 0.25f, y), ImVec2(x + cw * 2.25f, y + lh), Col(bg), radius);
            }
            if (opLen > 0 && at >= opAt && at < opAt + static_cast<uintptr_t>(opLen)) {
                const bool first = at == opAt, last = at + 1 == opAt + static_cast<uintptr_t>(opLen);
                const float x0 = x - cw * 0.25f - (first ? 0.0f : cw * 0.5f), x1 = x + cw * 2.25f + (last ? 0.0f : cw * 0.5f);
                dl->AddLine(ImVec2(x0, y + lh - 1.0f), ImVec2(x1, y + lh - 1.0f), Col(theme::Info()), std::max(1.0f, w::Stroke()));
            }
            char hx[4];
            if (valid[j]) std::snprintf(hx, sizeof(hx), "%02X", bytes[j]);
            else std::snprintf(hx, sizeof(hx), "??");
            dl->AddText(ImVec2(x, y + ty), tc, hx);
            if (ascii) {
                const char ch[2] = {valid[j] && bytes[j] >= 0x20 && bytes[j] < 0x7F ? static_cast<char>(bytes[j]) : '.', 0};
                dl->AddText(ImVec2(origin.x + addrW + bytesW + cw * (2.0f + static_cast<float>(j)), y + ty), cMuted, ch);
            }
        }
    }
    ImGui::InvisibleButton("##hexdump", ImVec2(std::max(1.0f, addrW + bytesW + (ascii ? cw * static_cast<float>(perRow + 2) : 0.0f)),
                                               lh * static_cast<float>(std::max(1, rows))));
    ImGui::PopFont();
}

// Legend of the hex dump colours: small swatches with captions, wrapping when the card is narrow.
void HexLegend() {
    struct Item { ImVec4 color; bool outline; const char* text; };
    const Item items[] = {
        {Alpha(theme::Accent(), 0.5f), false, "Pattern bytes"},
        {Alpha(theme::Accent(), 0.18f), false, "Wildcards"},
        {Alpha(theme::Bad(), 0.6f), false, "Mismatch"},
        {theme::Info(), true, "Operand read by resolve"},
    };
    ImGui::PushFont(theme::F().small);
    const float sz = w::Px(w::tok::kSpace3);
    const float lh = ImGui::GetTextLineHeight();
    for (int i = 0; i < IM_ARRAYSIZE(items); ++i) {
        const Item& it = items[i];
        const float wdt = sz + w::GapSm() + ImGui::CalcTextSize(it.text).x;
        if (i > 0) {
            if (FitsOnLine(wdt + w::Gap() - w::GapSm())) ImGui::SameLine(0.0f, w::Gap());
        }
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton(it.text, ImVec2(wdt, lh));
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 a(p.x, std::round(p.y + (lh - sz) * 0.5f)), b(p.x + sz, a.y + sz);
        if (it.outline) dl->AddRect(a, b, Col(it.color), w::RadiusSm() * 0.5f, 0, w::Stroke());
        else dl->AddRectFilled(a, b, Col(it.color), w::RadiusSm() * 0.5f);
        dl->AddText(ImVec2(p.x + sz + w::GapSm(), p.y), Col(theme::TextMuted()), it.text);
    }
    ImGui::PopFont();
}

// ------------------------------------------------------------------ page state
struct Editor {
    std::string name;
    char desc[256] = {};
    char pattern[1024] = {};
    char resolve[256] = {};
    char rva[32] = {};
    int  kind = 0;        // 0 address, 1 value
    bool required = false;

    bool                   tested = false;
    std::string            testError;
    std::vector<uintptr_t> hits;
    bool                   hitsCapped = false;
    Sig                    testSig;
    double                 testMs = 0.0;
    uintptr_t              previewAt = 0;
};

struct PageState {
    std::string selected;
    char filter[128] = {};
    bool onlyProblems = false;
    bool unsaved = false;
    int  guideOpen = -1;     // -1 = not decided yet (opens when a signature has a problem)
    bool helpOpen = false;
    Editor ed;

    char        makerAddr[64] = {};
    uintptr_t   makerAt = 0;
    bool        makerAtValid = false;
    std::string makerSig;
    size_t      makerMatches = 0;
    std::string makerError;
};

PageState& St() {
    static PageState s;
    return s;
}

void LoadEditor(Editor& ed, const Sig& s) {
    ed = Editor{};
    ed.name = s.name;
    CopyStr(ed.desc, sizeof(ed.desc), s.desc);
    CopyStr(ed.pattern, sizeof(ed.pattern), s.pattern);
    CopyStr(ed.resolve, sizeof(ed.resolve), s.resolve);
    if (s.manualRva) CopyStr(ed.rva, sizeof(ed.rva), w::Hex(s.manualRva));
    ed.kind = s.isValue ? 1 : 0;
    ed.required = s.required;
    ed.previewAt = static_cast<uintptr_t>(s.matchAt);
}

bool EditorToSig(const Editor& ed, Sig& s, std::string* err) {
    uint64_t rva = 0;
    if (!ParseHexValue(ed.rva, rva)) {
        if (err) *err = "Manual RVA must be a hex number such as 0x1A2B3C";
        return false;
    }
    s.desc = ed.desc;
    s.pattern = ed.pattern;
    s.resolve = ed.resolve;
    s.isValue = ed.kind == 1;
    s.required = ed.required;
    s.manualRva = rva;
    return true;
}

bool EditorDirty(const Editor& ed, const Sig& s) {
    uint64_t rva = 0;
    const bool rvaOk = ParseHexValue(ed.rva, rva);
    return s.desc != ed.desc || s.pattern != ed.pattern || s.resolve != ed.resolve || s.isValue != (ed.kind == 1) ||
           s.required != ed.required || !rvaOk || rva != s.manualRva;
}

void ResetResults(Sig& s) {
    s.status = Status::Unresolved;
    s.result = s.matchAt = 0;
    s.matches = 0;
    s.error.clear();
    s.resolveMs = 0;
}

void RunTest(Editor& ed, const Sig& base) {
    ed.tested = true;
    ed.testError.clear();
    ed.hits.clear();
    ed.hitsCapped = false;
    ed.testSig = base;
    if (!EditorToSig(ed, ed.testSig, &ed.testError)) return;
    ResetResults(ed.testSig);

    const double t0 = NowSeconds();
    if (ed.pattern[0]) {
        mem::Pattern p;
        if (!mem::ParsePattern(ed.pattern, p)) {
            ed.testError = "The pattern could not be parsed. Use hex bytes separated by spaces and ? for wildcards.";
        } else {
            const Range r = CodeRange();
            constexpr size_t kCap = 256;
            ed.hits = mem::FindAll(p, r.begin, r.end, kCap + 1);
            if (ed.hits.size() > kCap) {
                ed.hits.resize(kCap);
                ed.hitsCapped = true;
            }
        }
    }
    sigs::Resolve(ed.testSig);
    ed.testMs = (NowSeconds() - t0) * 1000.0;
    ed.previewAt = !ed.hits.empty() ? ed.hits.front() : static_cast<uintptr_t>(ed.testSig.matchAt);
}

std::string BuildReport() {
    const mem::Module& m = mem::Game();
    std::string out = "Paradox signature report\n";
    char line[512];
    std::snprintf(line, sizeof(line), "Game build: %s (0x%08X)   Fingerprint: 0x%016llX\n\n", FormatBuild(m.timestamp).c_str(), m.timestamp,
                  static_cast<unsigned long long>(sigs::Fingerprint()));
    out += line;
    for (const Sig& s : sigs::All()) {
        std::snprintf(line, sizeof(line), "%-28s %-11s %-22s matches=%zu%s%s\n", s.name.c_str(), StatusLabel(s.status), ResultText(s).c_str(),
                      s.matches, s.required ? " required" : "", s.error.empty() ? "" : (" error=" + s.error).c_str());
        out += line;
    }
    return out;
}

// ------------------------------------------------------------------ sections
std::string FileName(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return Utf8(slash == std::wstring::npos ? path : path.substr(slash + 1));
}

float FormLabelW() { return std::min(w::LabelW(), std::floor(ImGui::GetContentRegionAvail().x * 0.3f)); }

void DrawSummary(PageState& ps) {
    std::vector<Sig>& all = sigs::All();
    int ok = 0, manual = 0, failed = 0, reqFailed = 0, notFound = 0, ambiguous = 0, badResolve = 0;
    for (const Sig& s : all) {
        if (s.status == Status::Ok) ++ok;
        else if (s.status == Status::Manual) ++manual;
        else {
            ++failed;
            if (s.required) ++reqFailed;
            if (s.status == Status::NotFound) ++notFound;
            else if (s.status == Status::Ambiguous) ++ambiguous;
            else if (s.status == Status::BadResolve) ++badResolve;
        }
    }
    const mem::Module& m = mem::Game();

    w::BeginCard("##summary");
    w::BeginCardHeader("Signatures", FileName(sigs::CurrentFile()).c_str());
    if (ps.unsaved) w::Badge("Unsaved changes", theme::Warn());
    w::EndCardHeader();

    const int cols = ImGui::GetContentRegionAvail().x >= w::Px(680) ? 5 : 3;
    if (w::BeginColumns("##stats", cols)) {
        char v[64], sub[96];
        w::NextColumn();
        std::snprintf(v, sizeof(v), "%d / %zu", ok + manual, all.size());
        if (reqFailed > 0) {
            std::snprintf(sub, sizeof(sub), "%d required missing", reqFailed);
            w::Stat("Resolved", v, sub, theme::Bad());
        } else {
            w::Stat("Resolved", v, all.empty() ? "no signatures loaded" : "all required ok", all.empty() ? theme::Bad() : theme::Good());
        }
        w::NextColumn();
        std::snprintf(v, sizeof(v), "%d", failed);
        std::string parts;
        auto add = [&](int n, const char* what) {
            if (n <= 0) return;
            if (!parts.empty()) parts += ", ";
            parts += std::to_string(n) + " " + what;
        };
        add(notFound, "not found");
        add(ambiguous, "ambiguous");
        add(badResolve, "bad resolve");
        w::Stat("Failed", v, failed ? (parts.empty() ? "pending" : parts.c_str()) : "none", failed ? theme::Warn() : ImVec4(0, 0, 0, 0));
        w::NextColumn();
        std::snprintf(v, sizeof(v), "%d", manual);
        w::Stat("Manual", v, "using an RVA override");
        w::NextColumn();
        const std::string build = FormatBuild(m.timestamp);
        std::snprintf(v, sizeof(v), "%.10s", build.c_str());
        std::snprintf(sub, sizeof(sub), "0x%08X, %s", m.timestamp, build.size() > 11 ? build.c_str() + 11 : "");
        w::Stat("Game build", v, sub);
        w::NextColumn();
        const uint64_t fp = sigs::Fingerprint();
        std::snprintf(v, sizeof(v), "%08llX", static_cast<unsigned long long>(fp >> 32));
        w::Stat("Fingerprint", v, "must match every player");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("0x%016llX\nPlayers can only sync when their signature results are identical.", static_cast<unsigned long long>(fp));
        w::EndColumns();
    }

    w::VSpace(w::Gap());
    InfoRow("Signature file", Utf8(sigs::CurrentFile()));
    w::VSpace(w::Gap());

    // Left: scan / save / reload. Right: report and folder (moves below when the card is narrow).
    const char* saveLabel = ps.unsaved ? "Save changes" : "Save";
    if (w::PrimaryButton("Re-scan all")) {
        const double t0 = NowSeconds();
        sigs::ResolveAll();
        const double ms = (NowSeconds() - t0) * 1000.0;
        int nowOk = 0;
        for (const Sig& s : all) nowOk += Resolved(s) ? 1 : 0;
        Toast(nowOk == static_cast<int>(all.size()) ? ToastKind::Success : ToastKind::Warning, "Resolved %d of %zu signatures in %s ms",
              nowOk, all.size(), w::Number(ms).c_str());
        if (Sig* s = sigs::Find(ps.selected)) ps.ed.previewAt = static_cast<uintptr_t>(s->matchAt);
    }
    w::SameRow();
    if (w::Button(saveLabel, ps.unsaved ? w::ButtonKind::Primary : w::ButtonKind::Secondary)) {
        if (sigs::SaveFile(sigs::CurrentFile())) {
            ps.unsaved = false;
            Toast(ToastKind::Success, "Signatures saved");
        } else {
            Toast(ToastKind::Error, "Could not write %s", Utf8(sigs::CurrentFile()).c_str());
        }
    }
    w::SameRow();
    bool reload = false;
    if (ps.unsaved) reload = w::DangerButton("Reload", "Reloading discards the signature changes you applied but did not save.");
    else reload = w::SecondaryButton("Reload");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Read the signature file again and re-scan");
    if (reload) {
        if (sigs::LoadFile(sigs::CurrentFile())) {
            sigs::ResolveAll();
            ps.unsaved = false;
            if (const Sig* s = sigs::Find(ps.selected)) LoadEditor(ps.ed, *s);
            else ps.selected.clear();
            Toast(ToastKind::Info, "Signatures reloaded");
        } else {
            Toast(ToastKind::Error, "Could not read %s", Utf8(sigs::CurrentFile()).c_str());
        }
    }

    const float rightW = w::ButtonW("Copy report") + w::GapSm() + w::ButtonW("Open folder");
    if (FitsOnLine(w::Gap() - w::GapSm() + rightW)) {
        ImGui::SameLine(0.0f, w::Gap());
        w::AlignRight(rightW);
    } else {
        w::VSpace(w::GapSm());
    }
    w::BeginButtonRow(2);
    if (w::RowButton("Copy report")) {
        ImGui::SetClipboardText(BuildReport().c_str());
        Toast(ToastKind::Success, "Signature report copied");
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Copies every signature's status and result, handy when asking for help after a patch");
    if (w::RowButton("Open folder")) {
        std::wstring dir = sigs::CurrentFile();
        const size_t slash = dir.find_last_of(L"\\/");
        if (slash != std::wstring::npos) dir.resize(slash);
        if (!dir.empty()) ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    w::EndButtonRow();
    if (ps.unsaved) {
        w::VSpace(w::GapSm());
        w::Caption("Applied edits are live now but are lost on restart until you save.");
    }
    w::EndCard();
}

void DrawPatchGuide(PageState& ps, bool hasProblems) {
    if (ps.guideOpen < 0) ps.guideOpen = hasProblems ? 1 : 0;
    bool open = ps.guideOpen != 0;
    w::BeginCard("##guide");
    const bool roomy = ImGui::GetContentRegionAvail().x >= w::Px(640);
    DisclosureHeader("Fixing signatures after a game update", roomy && hasProblems ? "Some signatures need attention" : nullptr, &open);
    ps.guideOpen = open ? 1 : 0;
    if (open) {
        static const char* kSteps[] = {
            "Click Re-scan all. Rows marked Not found or Ambiguous need attention (they sort to the top).",
            "Select a failing row. Its pattern no longer matches the new game code. Try shortening it from the end or replacing "
            "changed bytes with ? wildcards, then press Test until it shows exactly 1 match.",
            "If it cannot be repaired, find the new location: use the Memory scanner page to find the value, then an external "
            "debugger's \"find what accesses this address\" to get an instruction that uses it.",
            "Paste that instruction's address into the Signature maker below, Generate, then Use in editor. Paradox suggests the "
            "resolve expression for common instructions.",
            "Press Apply, check the result, then Save. Share the saved sigs.ini with the other players: multiplayer only connects "
            "when every fingerprint matches.",
        };
        NumberedSteps(kSteps, IM_ARRAYSIZE(kSteps));
    }
    w::EndCard();
}

// Logical columns of the signature table (the narrow layout hides some).
enum Col7 : int { kColStatus, kColName, kColGroup, kColResult, kColMatches, kColTime, kColReq };

void DrawTable(PageState& ps) {
    std::vector<Sig>& all = sigs::All();
    std::vector<int> rows;
    rows.reserve(all.size());
    for (size_t i = 0; i < all.size(); ++i) {
        const Sig& s = all[i];
        if (ps.onlyProblems && !IsProblem(s)) continue;
        if (!ContainsNoCase(s.name, ps.filter) && !ContainsNoCase(s.group, ps.filter) && !ContainsNoCase(s.desc, ps.filter)) continue;
        rows.push_back(static_cast<int>(i));
    }

    w::BeginCard("##sigtable");
    char hint[64];
    std::snprintf(hint, sizeof(hint), "%s of %s shown", w::Number(static_cast<double>(rows.size())).c_str(),
                  w::Number(static_cast<double>(all.size())).c_str());
    w::BeginCardHeader("All signatures", hint);
    w::CardHeaderRight();
    w::Toggle("Only problems", &ps.onlyProblems);
    w::EndCardHeader();
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
    w::SearchBox("sigfilter", ps.filter, sizeof(ps.filter), "Filter by name, group or description");
    w::VSpace(w::GapSm());

    // Column set by width: every column when roomy, the essentials in narrow windows.
    const float avail = ImGui::GetContentRegionAvail().x;
    int ids[7];
    int n = 0;
    const bool wide = avail >= w::Px(840), medium = avail >= w::Px(600);
    ids[n++] = kColStatus;
    ids[n++] = kColName;
    if (medium) ids[n++] = kColGroup;
    ids[n++] = kColResult;
    if (medium) ids[n++] = kColMatches;   // narrow: the status badge already says unique / ambiguous
    if (wide) ids[n++] = kColTime;
    if (medium) ids[n++] = kColReq;

    const float rowH = w::Px(28);   // kit dense row height (header row is the same)
    const float tableH = std::clamp(rowH * static_cast<float>(rows.size() + 1) + 2.0f, rowH * 2.0f + 2.0f, w::Px(336));
    const char* tableId = wide ? "##sigs_wide" : medium ? "##sigs_medium" : "##sigs_narrow";
    if (w::BeginTable(tableId, n, ImGuiTableFlags_Sortable | ImGuiTableFlags_Resizable, tableH, true)) {
        for (int c = 0; c < n; ++c) {
            switch (ids[c]) {
            case kColStatus: w::TableColumn("Status", w::Px(104), w::Align::Left, ImGuiTableColumnFlags_DefaultSort); break;
            case kColName: w::TableColumn("Name", -2.0f); break;
            case kColGroup: w::TableColumn("Group", -0.7f); break;
            case kColResult:
                if (medium) w::TableColumn("Result", -1.1f);
                else w::TableColumn("Result", std::round(TextW(Mono(), "0x7FF600000000") + w::Px(w::tok::kSpace2) * 2.0f));
                break;
            case kColMatches: w::TableColumn("Matches", w::Px(72), w::Align::Right, ImGuiTableColumnFlags_PreferSortDescending); break;
            case kColTime: w::TableColumn("Time", w::Px(72), w::Align::Right, ImGuiTableColumnFlags_PreferSortDescending); break;
            case kColReq: w::TableColumn("Required", w::Px(72), w::Align::Center); break;
            default: break;
            }
        }
        w::TableHeaders();

        if (const ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs(); specs && specs->SpecsCount > 0) {
            const ImGuiTableColumnSortSpecs& sp = specs->Specs[0];
            const bool asc = sp.SortDirection != ImGuiSortDirection_Descending;
            const int key = sp.ColumnIndex >= 0 && sp.ColumnIndex < n ? ids[sp.ColumnIndex] : kColStatus;
            std::stable_sort(rows.begin(), rows.end(), [&](int ia, int ib) {
                const Sig& a = all[static_cast<size_t>(ia)];
                const Sig& b = all[static_cast<size_t>(ib)];
                int c = 0;
                switch (key) {
                case kColStatus: c = StatusRank(a.status) - StatusRank(b.status); if (!c) c = a.name.compare(b.name); break;
                case kColName: c = a.name.compare(b.name); break;
                case kColGroup: c = a.group.compare(b.group); if (!c) c = a.name.compare(b.name); break;
                case kColResult: c = a.result < b.result ? -1 : a.result > b.result ? 1 : 0; break;
                case kColMatches: c = a.matches < b.matches ? -1 : a.matches > b.matches ? 1 : 0; break;
                case kColTime: c = a.resolveMs < b.resolveMs ? -1 : a.resolveMs > b.resolveMs ? 1 : 0; break;
                case kColReq: c = static_cast<int>(b.required) - static_cast<int>(a.required); break;
                default: break;
                }
                return asc ? c < 0 : c > 0;
            });
        }

        for (int idx : rows) {
            const Sig& s = all[static_cast<size_t>(idx)];
            w::TableRow();
            ImGui::PushID(s.name.c_str());
            for (int c = 0; c < n; ++c) {
                ImGui::TableNextColumn();
                switch (ids[c]) {
                case kColStatus: {
                    const ImVec2 cp = ImGui::GetCursorPos();
                    const bool sel = ps.selected == s.name;
                    if (ImGui::Selectable("##row", sel, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap,
                                          ImVec2(0.0f, ImGui::GetTextLineHeight()))) {
                        if (!sel) {
                            ps.selected = s.name;
                            LoadEditor(ps.ed, s);
                        }
                    }
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal) && (!s.desc.empty() || !s.error.empty())) {
                        if (ImGui::BeginTooltip()) {
                            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0f);
                            if (!s.desc.empty()) ImGui::TextUnformatted(s.desc.c_str());
                            if (!s.error.empty()) {
                                ImGui::PushStyleColor(ImGuiCol_Text, theme::Bad());
                                ImGui::TextUnformatted(s.error.c_str());
                                ImGui::PopStyleColor();
                            }
                            ImGui::PopTextWrapPos();
                            ImGui::EndTooltip();
                        }
                    }
                    ImGui::SetCursorPos(cp);
                    w::Badge(StatusLabel(s.status), StatusColor(s.status));
                    break;
                }
                case kColName: w::CellMono(s.name.c_str()); break;
                case kColGroup: w::CellText(s.group.c_str(), theme::TextMuted()); break;
                case kColResult: w::CellMono(ResultText(s).c_str(), Resolved(s) ? theme::Text() : theme::TextMuted()); break;
                case kColMatches:
                    w::CellMono(w::Number(static_cast<double>(s.matches)).c_str(),
                                s.matches == 1 ? theme::Text() : s.matches == 0 ? theme::TextMuted() : theme::Warn());
                    break;
                case kColTime: w::CellMono((w::Fixed(s.resolveMs, 1) + " ms").c_str(), theme::TextMuted()); break;
                case kColReq:
                    if (s.required) {
                        const ImVec2 p = ImGui::GetCursorScreenPos();
                        const float cwid = ImGui::GetContentRegionAvail().x;
                        const float lineH = rowH - w::Px(w::tok::kSpace1) * 2.0f;
                        w::DrawIcon(ImGui::GetWindowDrawList(), w::Icon::Check, ImVec2(std::round(p.x + cwid * 0.5f), std::round(p.y + lineH * 0.5f)),
                                    Col(theme::TextMuted()));
                    }
                    break;
                default: break;
                }
            }
            ImGui::PopID();
        }
        w::EndTable();
    }
    if (rows.empty()) {
        w::VSpace(w::GapSm());
        w::Muted(all.empty() ? "No signatures loaded. Check that data/sigs.ini exists next to Paradox.dll, then Reload."
                             : "No signatures match the filter.");
    } else if (ps.selected.empty()) {
        w::VSpace(w::GapSm());
        w::Caption("Select a signature to inspect, test and edit it.");
    }
    w::EndCard();
}

// "Suggested resolve" row for an instruction at 'at' (optionally with a Use button for the editor).
void DrawHint(PageState& ps, uintptr_t at, bool forEditor) {
    const ResolveHint h = SuggestResolve(at);
    if (!h.ok) return;
    char value[64];
    if (h.isValue) std::snprintf(value, sizeof(value), "0x%llX", static_cast<unsigned long long>(h.result));
    else std::snprintf(value, sizeof(value), "%s", Addr(h.result).c_str());
    const std::string text = h.resolve + " gives " + value + " (" + h.what + ")";
    w::BeginForm(forEditor ? "##hint_editor" : "##hint_maker", forEditor ? w::ButtonW("Use") : 0.0f, FormLabelW());
    w::FormRow("Suggested resolve");
    const float vw = ImGui::CalcItemWidth();
    ImGui::PushFont(Mono());
    const std::string shown = FitMiddle(Mono(), text, vw);
    ImGui::TextUnformatted(shown.c_str());
    ImGui::PopFont();
    if (shown != text && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", text.c_str());
    if (forEditor && w::FormAction() && w::SecondaryButton("Use", ImVec2(w::FormActionW(), 0))) {
        CopyStr(ps.ed.resolve, sizeof(ps.ed.resolve), h.resolve);
        ps.ed.kind = h.isValue ? 1 : 0;
    }
    w::EndForm();
}

void DrawEditor(PageState& ps) {
    Sig* sig = sigs::Find(ps.selected);
    if (!sig) {
        ps.selected.clear();
        return;
    }
    Editor& ed = ps.ed;
    if (ed.name != sig->name) LoadEditor(ed, *sig);
    const bool dirty = EditorDirty(ed, *sig);

    w::BeginCard("##editor");
    const bool roomy = ImGui::GetContentRegionAvail().x >= w::Px(560);
    bool close = false;
    w::BeginCardHeader(sig->name.c_str(), roomy && !sig->group.empty() ? sig->group.c_str() : nullptr);
    if (dirty) w::Badge("Edited", theme::Warn());
    w::CardHeaderRight();
    if (w::Button("Close", w::ButtonKind::Ghost)) close = true;
    w::EndCardHeader();
    if (close) {
        ps.selected.clear();
        w::EndCard();
        return;
    }

    InfoRow("Status", std::string(StatusLabel(sig->status)) + (sig->required ? ", required" : ", optional"), StatusColor(sig->status));
    InfoRow("Current result", ResultText(*sig));
    if (sig->matchAt) InfoRow("Matched at", Addr(sig->matchAt));
    if (!sig->error.empty()) {
        w::VSpace(w::GapSm());
        Paragraph(sig->error.c_str(), theme::Bad());
    }
    w::VSpace(w::Gap());

    // Form
    const float labelW = FormLabelW();
    const float valueX = ImGui::GetCursorPosX() + labelW;
    w::BeginForm("##editform", 0.0f, labelW);
    w::FormRow("Description");
    ImGui::InputText("##desc", ed.desc, sizeof(ed.desc));
    w::FormRow("Pattern", "Hex bytes separated by spaces, ? for a wildcard byte.");
    InputMono("##pattern", "48 8B 05 ? ? ? ? 48 85 C0", ed.pattern, sizeof(ed.pattern), ImGuiInputTextFlags_CharsUppercase);
    mem::Pattern parsed;
    const bool patternOk = ed.pattern[0] == '\0' || mem::ParsePattern(ed.pattern, parsed);
    if (!patternOk) {
        FormNote(valueX, "Invalid pattern: use hex bytes separated by spaces, ? for wildcards", theme::Bad());
    } else if (ed.pattern[0]) {
        const size_t wild = static_cast<size_t>(std::count(parsed.bytes.begin(), parsed.bytes.end(), static_cast<int16_t>(-1)));
        char note[64];
        std::snprintf(note, sizeof(note), "%zu bytes, %zu wildcards", parsed.bytes.size(), wild);
        FormNote(valueX, note, theme::TextMuted());
    } else {
        FormNote(valueX, "Empty pattern: the manual RVA below is used", theme::TextMuted());
    }
    w::FormRow("Resolve", "How the match becomes an address or a value. See Resolve syntax at the bottom of the page.");
    InputMono("##resolve", "+3 rip4", ed.resolve, sizeof(ed.resolve));
    w::FormRow("Kind", "Address: the result is a location in memory (a global, a function). Value: the resolve reads a "
                       "number, usually a structure field offset, with i8, i32 or u32.");
    static const char* kKinds[] = {"Address", "Value"};
    ImGui::SetNextItemWidth(std::min(ImGui::CalcItemWidth(), w::Px(240)));
    w::Segmented("##kind", &ed.kind, kKinds, 2, true);
    w::FormRow("Required", "Required signatures must resolve for the features that depend on them to be enabled.");
    w::Toggle("##required", &ed.required);
    w::FormRow("Manual RVA", "Optional override, relative to the game's base address (exe+RVA). Used when the pattern is empty "
                             "or fails. RVAs break on every game update, so prefer a pattern.");
    InputMono("##rva", "none", ed.rva, sizeof(ed.rva));
    w::EndForm();

    w::VSpace(w::Gap());
    const int buttons = sig->matchAt ? 4 : 3;
    w::BeginButtonRow(buttons);
    if (w::RowButton("Apply", w::ButtonKind::Primary)) {
        std::string err;
        if (!patternOk) {
            Toast(ToastKind::Error, "Fix the pattern before applying");
        } else if (!EditorToSig(ed, *sig, &err)) {
            Toast(ToastKind::Error, "%s", err.c_str());
        } else {
            sigs::Resolve(*sig);
            ps.unsaved = true;
            ed.previewAt = static_cast<uintptr_t>(sig->matchAt);
            if (Resolved(*sig)) Toast(ToastKind::Success, "%s resolved to %s", sig->name.c_str(), ResultText(*sig).c_str());
            else Toast(ToastKind::Warning, "%s: %s", sig->name.c_str(), StatusLabel(sig->status));
        }
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Re-resolve this signature with the values above (live immediately, Save to keep)");
    if (w::RowButton("Test")) RunTest(ed, *sig);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Search the game code with the pattern above without changing anything");
    ImGui::BeginDisabled(!dirty);
    if (w::RowButton("Revert")) LoadEditor(ed, *sig);
    ImGui::EndDisabled();
    if (sig->matchAt) {
        if (w::RowButton("Regenerate pattern")) {
            size_t matches = 0;
            const std::string p = sigs::MakeSignature(static_cast<uintptr_t>(sig->matchAt), 64, &matches);
            if (p.empty()) {
                Toast(ToastKind::Error, "Could not build a pattern at %s", Addr(sig->matchAt).c_str());
            } else {
                CopyStr(ed.pattern, sizeof(ed.pattern), p);
                Toast(matches == 1 ? ToastKind::Success : ToastKind::Warning, "New pattern has %zu match%s", matches, matches == 1 ? "" : "es");
            }
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Build a fresh unique pattern starting at the current match (keeps the resolve expression valid).\n"
                              "Useful to harden a signature before the next game update.");
    }
    w::EndButtonRow();

    // Test results
    if (ed.tested) {
        w::VSpace(w::Gap());
        const size_t n = ed.hits.size();
        char ms[32];
        std::snprintf(ms, sizeof(ms), "%s ms", w::Fixed(ed.testMs, 1).c_str());
        w::BeginCardHeader("Test result", ed.testError.empty() ? ms : nullptr);
        if (ed.testError.empty()) {
            if (!ed.pattern[0]) w::Badge("No pattern", theme::TextMuted());
            else if (n == 0) w::Badge("No match", theme::Bad());
            else if (n == 1) w::Badge("Unique", theme::Good());
            else w::Badge("Ambiguous", theme::Warn());
        }
        w::EndCardHeader();
        if (!ed.testError.empty()) {
            Paragraph(ed.testError.c_str(), theme::Bad());
        } else {
            if (ed.pattern[0]) {
                char m[96];
                std::snprintf(m, sizeof(m), "%s%zu match%s in game code", ed.hitsCapped ? "more than " : "", n, n == 1 ? "" : "es");
                InfoRow("Matches", m);
            }
            InfoRow("Resolves to", ResultText(ed.testSig), Resolved(ed.testSig) ? theme::Text() : theme::TextMuted());
            InfoRow("Status", StatusLabel(ed.testSig.status), StatusColor(ed.testSig.status));
            if (!ed.testSig.error.empty()) {
                w::VSpace(w::GapSm());
                Paragraph(ed.testSig.error.c_str(), theme::Bad());
            }
            if (n > 1) {
                w::VSpace(w::GapSm());
                Paragraph("Make the pattern longer or replace fewer bytes with wildcards until exactly one match remains.");
            }
            if (n > 0) {
                w::VSpace(w::Gap());
                w::Muted("First matches, click one to preview its bytes");
                w::VSpace(w::GapSm());
                const size_t shown = std::min<size_t>(n, 8);
                for (size_t i = 0; i < shown; ++i) {
                    const std::string a = Addr(ed.hits[i]);
                    if (i > 0 && FitsOnLine(w::ButtonW(a.c_str()))) w::SameRow();
                    ImGui::PushID(static_cast<int>(i));
                    const bool cur = ed.previewAt == ed.hits[i];
                    if (w::Button(a.c_str(), cur ? w::ButtonKind::Secondary : w::ButtonKind::Ghost)) ed.previewAt = ed.hits[i];
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", w::Hex(ed.hits[i]).c_str());
                    ImGui::PopID();
                }
            }
        }
    }

    // Byte preview + resolve suggestion
    if (ed.previewAt && mem::IsReadable(ed.previewAt, 1)) {
        w::VSpace(w::Gap());
        w::CardHeader("Bytes at match", Addr(ed.previewAt).c_str());
        const OperandSpan op = FirstOperand(ed.resolve);
        const bool showPat = patternOk && ed.pattern[0];
        const int dumpBytes = std::max(64, showPat ? static_cast<int>(parsed.bytes.size()) : 0);
        HexDump(ed.previewAt, dumpBytes, showPat ? &parsed.bytes : nullptr, ed.previewAt,
                op.ok ? static_cast<uintptr_t>(static_cast<int64_t>(ed.previewAt) + op.offset) : 0, op.ok ? op.len : 0);
        w::VSpace(w::GapSm());
        HexLegend();
        w::VSpace(w::Gap());
        DrawHint(ps, ed.previewAt, true);
    }
    w::EndCard();
}

void DrawMaker(PageState& ps) {
    w::BeginCard("##maker");
    const bool roomy = ImGui::GetContentRegionAvail().x >= w::Px(560);
    w::CardHeader("Signature maker", roomy ? "Build a unique pattern for any code address" : nullptr);
    Paragraph("Enter the address of an instruction (exe+RVA or an absolute address). Point it at code that reads or writes "
              "your value, not at the value itself.");
    w::VSpace(w::Gap());

    const float labelW = FormLabelW();
    const float valueX = ImGui::GetCursorPosX() + labelW;
    bool isRva = false;
    uintptr_t at = 0;
    w::BeginForm("##makerform", w::ButtonW("Generate"), labelW);
    w::FormRow("Address");
    const bool enter = InputMono("##makeraddr", "exe+0x1A2B3C", ps.makerAddr, sizeof(ps.makerAddr), ImGuiInputTextFlags_EnterReturnsTrue);
    const bool addrOk = ParseAddress(ps.makerAddr, at, isRva);
    bool gen = false;
    if (w::FormAction()) {
        ImGui::BeginDisabled(!addrOk);
        gen = w::PrimaryButton("Generate", ImVec2(w::FormActionW(), 0));
        ImGui::EndDisabled();
    }
    gen = gen || (enter && addrOk);
    if (ps.makerAddr[0] && !addrOk) FormNote(valueX, "Not an address. Examples: exe+0x1A2B3C, 0x7FF6A1B2C3D4", theme::Bad());
    if (const Sig* sel = sigs::Find(ps.selected); sel && sel->matchAt) {
        w::FormRow("Selected signature");
        if (w::SecondaryButton("Use its match")) CopyStr(ps.makerAddr, sizeof(ps.makerAddr), Addr(sel->matchAt));
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Fill in the address where %s currently matches", sel->name.c_str());
    }
    w::EndForm();
    if (gen) {
        ps.makerAt = at;
        ps.makerAtValid = true;
        ps.makerMatches = 0;
        ps.makerError.clear();
        ps.makerSig = sigs::MakeSignature(at, 64, &ps.makerMatches);
        if (ps.makerSig.empty()) ps.makerError = "Could not read code at this address.";
    }

    if (addrOk && mem::IsReadable(at, 1)) {
        const Range code = CodeRange();
        const bool inCode = at >= code.begin && at < code.end;
        w::VSpace(w::Gap());
        HexDump(at, 32, nullptr, 0, 0, 0);
        if (!inCode) {
            w::VSpace(w::GapSm());
            Paragraph("This address is outside the game's code section. Signatures must point at code: find an instruction "
                      "that accesses this location and use its address instead.",
                      theme::Warn());
        } else {
            w::VSpace(w::Gap());
            DrawHint(ps, at, false);
        }
    } else if (addrOk) {
        w::VSpace(w::GapSm());
        Paragraph("Nothing readable at this address.", theme::Bad());
    }

    if (ps.makerAtValid) {
        w::VSpace(w::Gap());
        if (!ps.makerError.empty()) {
            Paragraph(ps.makerError.c_str(), theme::Bad());
        } else {
            char hint[96];
            std::snprintf(hint, sizeof(hint), "%zu match%s for %s", ps.makerMatches, ps.makerMatches == 1 ? "" : "es", Addr(ps.makerAt).c_str());
            w::BeginCardHeader("Generated pattern", roomy ? hint : nullptr);
            w::Badge(ps.makerMatches == 1 ? "Unique" : "Not unique", ps.makerMatches == 1 ? theme::Good() : theme::Warn());
            w::EndCardHeader();
            const bool canUse = !ps.selected.empty();
            const float actionW = w::ButtonW("Copy") + (canUse ? w::GapSm() + w::ButtonW("Use in editor") : 0.0f);
            w::BeginForm("##madeform", actionW, labelW);
            w::FormRow("Pattern");
            char buf[512];
            CopyStr(buf, sizeof(buf), ps.makerSig);
            InputMono("##madesig", "", buf, sizeof(buf), ImGuiInputTextFlags_ReadOnly | ImGuiInputTextFlags_AutoSelectAll);
            if (w::FormAction()) {
                if (w::SecondaryButton("Copy")) {
                    ImGui::SetClipboardText(ps.makerSig.c_str());
                    Toast(ToastKind::Success, "Signature copied");
                }
                if (canUse) {
                    w::SameRow();
                    if (w::PrimaryButton("Use in editor")) {
                        CopyStr(ps.ed.pattern, sizeof(ps.ed.pattern), ps.makerSig);
                        const ResolveHint h = SuggestResolve(ps.makerAt);
                        if (h.ok) {
                            CopyStr(ps.ed.resolve, sizeof(ps.ed.resolve), h.resolve);
                            ps.ed.kind = h.isValue ? 1 : 0;
                        }
                        ps.ed.previewAt = ps.makerAt;
                        Toast(ToastKind::Info, "Pattern copied into %s. Test, then Apply.", ps.selected.c_str());
                    }
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Put this pattern (and the suggested resolve) into the selected signature");
                }
            }
            w::EndForm();
            if (ps.makerMatches != 1) {
                w::VSpace(w::GapSm());
                Paragraph("No unique pattern within 64 bytes. Try an instruction a little earlier, ideally near the start of a function.");
            }
        }
    }
    w::EndCard();
}

void DrawResolveHelp(PageState& ps) {
    w::BeginCard("##dslhelp");
    const bool roomy = ImGui::GetContentRegionAvail().x >= w::Px(560);
    if (!DisclosureHeader("Resolve syntax", roomy ? "How a match becomes an address or value" : nullptr, &ps.helpOpen)) {
        w::EndCard();
        return;
    }
    Paragraph("A resolve is a list of steps applied to a cursor that starts at the first byte of the match. The result is either "
              "an address (kind Address) or a number read from the code (kind Value).");
    w::VSpace(w::Gap());
    static const char* kRows[][2] = {
        {"+N, -N", "Move the cursor N bytes (decimal or 0x hex)."},
        {"rip4", "Cursor is on a 32-bit RIP-relative displacement: follow it to the address it refers to."},
        {"rip4+K", "Same, for instructions with K more bytes after the displacement (an immediate), e.g. rip4+1."},
        {"call", "Cursor is on an E8 or E9 call or jump: follow it to the target function."},
        {"deref", "Read the 8-byte pointer stored at the cursor."},
        {"i8 u8 i16 u16 i32 u32", "Read an immediate or displacement of that size as the value (kind Value)."},
        {"rva", "Ignore the match and use the manual RVA."},
    };
    if (w::BeginTable("##dsl", 2, 0, 0.0f, true)) {
        w::TableColumn("Step", std::min(w::Px(176), std::floor(ImGui::GetContentRegionAvail().x * 0.35f)));
        w::TableColumn("Meaning");
        w::TableHeaders();
        for (const auto& r : kRows) {
            w::TableRow();
            ImGui::TableNextColumn();
            CellWrapped(r[0], true);
            ImGui::TableNextColumn();
            CellWrapped(r[1]);
        }
        w::EndTable();
    }
    w::VSpace(w::Gap());
    w::CardHeader("Examples");
    static const char* kEx[][3] = {
        {"48 8B 05 ? ? ? ? 48 85 C0", "+3 rip4", "mov rax,[rip+X]: the global X (e.g. a pointer to the country table)."},
        {"80 3D ? ? ? ? 00 74 ?", "+2 rip4+1", "cmp byte [rip+X],0: the flag X; one immediate byte follows the displacement."},
        {"E8 ? ? ? ? 84 C0 74 ?", "call", "call F; test al,al: the function F."},
        {"8B 81 ? ? ? ? 89 44 24", "+2 i32", "mov eax,[rcx+N]: the field offset N (kind Value)."},
        {"48 8B 05 ? ? ? ? 48 8B 08", "+3 rip4 deref", "The object a global points to (only valid while that object exists)."},
    };
    if (w::BeginTable("##ex", 3, 0, 0.0f, true)) {
        w::TableColumn("Pattern", -1.3f);
        w::TableColumn("Resolve", w::Px(120));
        w::TableColumn("Meaning", -1.7f);
        w::TableHeaders();
        for (const auto& r : kEx) {
            w::TableRow();
            ImGui::TableNextColumn();
            CellWrapped(r[0], true);
            ImGui::TableNextColumn();
            CellWrapped(r[1], true);
            ImGui::TableNextColumn();
            CellWrapped(r[2]);
        }
        w::EndTable();
    }
    w::EndCard();
}

void DrawOffsets() {
    PageState& ps = St();
    bool hasProblems = false;
    for (const Sig& s : sigs::All()) hasProblems = hasProblems || IsProblem(s);

    DrawSummary(ps);
    w::CardGap();
    DrawPatchGuide(ps, hasProblems);
    w::CardGap();
    DrawTable(ps);
    if (!ps.selected.empty()) {
        w::CardGap();
        DrawEditor(ps);
    }
    w::CardGap();
    DrawMaker(ps);
    w::CardGap();
    DrawResolveHelp(ps);
}

} // namespace

void RegisterOffsetsPage() {
    RegisterPage(Page{"offsets", "Offsets", "Tools", "Signature status and offset finder", &DrawOffsets, nullptr});
}

} // namespace sc::ui
