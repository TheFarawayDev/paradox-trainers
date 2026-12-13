// Tools > Log: live view of sc::log with level filters, channel filter, search and copy.
// Built on the widget kit (docs/UI_KIT.md): toolbar of ControlH controls, then one card that holds
// the scrolling log table and fills the rest of the page.
#include "ui/ui.h"
#include "core/core.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace sc::ui {
namespace {

ImVec4 Alpha(ImVec4 c, float a) { c.w *= a; return c; }
ImU32 Col(ImVec4 c) { return ImGui::GetColorU32(c); }

struct LogPage {
    uint64_t version = ~0ull;
    double   lastPull = -1.0;
    std::vector<log::Entry> entries;
    std::vector<int> filtered;
    std::vector<std::string> channels;   // sorted, unique
    bool  levels[4] = {true, true, true, true};
    int   counts[4] = {};
    int   channel = 0;                    // 0 = all, else channels[channel - 1]
    char  search[128] = {};
    bool  autoScroll = true;
    bool  filterDirty = true;
    double clearedAt = -1.0;              // hide entries at or before this time
    int   selected = -1;                  // index into entries
};

LogPage& St() {
    static LogPage s;
    return s;
}

ImVec4 LevelColor(log::Level l) {
    switch (l) {
    case log::Level::Debug: return theme::TextMuted();
    case log::Level::Info: return theme::Info();
    case log::Level::Warn: return theme::Warn();
    case log::Level::Error: return theme::Bad();
    }
    return theme::Text();
}

const char* LevelName(log::Level l) {
    switch (l) {
    case log::Level::Debug: return "Debug";
    case log::Level::Info: return "Info";
    case log::Level::Warn: return "Warning";
    case log::Level::Error: return "Error";
    }
    return "Unknown";
}

std::string FormatTime(double t) {
    if (t < 0) t = 0;
    const long long ms = static_cast<long long>(t * 1000.0 + 0.5);
    const long long h = ms / 3600000, m = (ms / 60000) % 60, sec = (ms / 1000) % 60, rem = ms % 1000;
    char buf[32];
    if (h > 0) std::snprintf(buf, sizeof(buf), "%lld:%02lld:%02lld.%03lld", h, m, sec, rem);
    else std::snprintf(buf, sizeof(buf), "%02lld:%02lld.%03lld", m, sec, rem);
    return buf;
}

bool ContainsNoCase(const std::string& hay, const char* needle) {
    if (!*needle) return true;
    const size_t n = std::strlen(needle);
    if (n > hay.size()) return false;
    for (size_t i = 0; i + n <= hay.size(); ++i) {
        size_t j = 0;
        while (j < n && std::tolower(static_cast<unsigned char>(hay[i + j])) == std::tolower(static_cast<unsigned char>(needle[j]))) ++j;
        if (j == n) return true;
    }
    return false;
}

std::string LineText(const log::Entry& e) {
    std::string s = "[" + FormatTime(e.time) + "] ";
    s += LevelName(e.level);
    s += " ";
    s += e.channel;
    s += ": ";
    s += e.text;
    return s;
}

void Pull(LogPage& st) {
    const double now = NowSeconds();
    const uint64_t v = log::Version();
    if (v == st.version || (st.lastPull >= 0 && now - st.lastPull < 0.1)) return;
    st.version = v;
    st.lastPull = now;
    const std::string selChannel = st.channel > 0 && st.channel <= static_cast<int>(st.channels.size()) ? st.channels[static_cast<size_t>(st.channel - 1)] : "";
    st.entries = log::Snapshot();
    for (const log::Entry& e : st.entries)
        if (std::find(st.channels.begin(), st.channels.end(), e.channel) == st.channels.end()) st.channels.push_back(e.channel);
    std::sort(st.channels.begin(), st.channels.end());
    st.channel = 0;
    for (size_t i = 0; i < st.channels.size(); ++i)
        if (st.channels[i] == selChannel) st.channel = static_cast<int>(i) + 1;
    st.selected = -1;
    st.filterDirty = true;
}

void Refilter(LogPage& st) {
    if (!st.filterDirty) return;
    st.filterDirty = false;
    st.filtered.clear();
    std::fill(std::begin(st.counts), std::end(st.counts), 0);
    const std::string* ch = st.channel > 0 ? &st.channels[static_cast<size_t>(st.channel - 1)] : nullptr;
    for (size_t i = 0; i < st.entries.size(); ++i) {
        const log::Entry& e = st.entries[i];
        if (e.time <= st.clearedAt) continue;
        if (ch && e.channel != *ch) continue;
        if (!ContainsNoCase(e.text, st.search) && !ContainsNoCase(e.channel, st.search)) continue;
        const int li = static_cast<int>(e.level);
        if (li >= 0 && li < 4) ++st.counts[li];
        if (li >= 0 && li < 4 && !st.levels[li]) continue;
        st.filtered.push_back(static_cast<int>(i));
    }
}

// ------------------------------------------------------------------ level filter chips
// ControlH tall chip: tinted when the level is shown, outlined when hidden. Dot and label are drawn.
float ChipW(const char* label, int count) {
    char text[48];
    std::snprintf(text, sizeof(text), "%s %s", label, w::Number(count).c_str());
    ImGui::PushFont(theme::F().small);
    const float tw = ImGui::CalcTextSize(text).x;
    ImGui::PopFont();
    return std::round(tw + w::Px(w::tok::kSpace3) * 2.0f + w::Px(w::tok::kSpace2) + w::Px(w::tok::kSpace1));
}

bool LevelChip(const char* label, int count, ImVec4 color, bool* on) {
    char text[48];
    std::snprintf(text, sizeof(text), "%s %s", label, w::Number(count).c_str());
    const float wdt = ChipW(label, count);
    const float h = w::ControlH();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton(label, ImVec2(wdt, h));
    const bool hov = ImGui::IsItemHovered();
    if (hov) ImGui::SetTooltip(*on ? "Hide %s lines" : "Show %s lines", label);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 q(p.x + wdt, p.y + h);
    if (*on) dl->AddRectFilled(p, q, Col(Alpha(color, hov ? 0.24f : 0.16f)), w::Radius());
    else dl->AddRect(p, q, Col(hov ? theme::TextMuted() : theme::Border()), w::Radius());
    const float padX = w::Px(w::tok::kSpace3);
    const float dotR = w::Px(w::tok::kSpace1) * 0.75f;
    const float cy = std::round(p.y + h * 0.5f);
    dl->AddCircleFilled(ImVec2(p.x + padX + dotR, cy), dotR, Col(*on ? color : Alpha(theme::TextMuted(), 0.6f)));
    ImFont* f = theme::F().small ? theme::F().small : ImGui::GetFont();
    const float px = f->FontSize * ImGui::GetIO().FontGlobalScale;
    dl->AddText(f, px, ImVec2(p.x + padX + w::Px(w::tok::kSpace2) + w::Px(w::tok::kSpace1), std::floor(cy - px * 0.5f)),
                Col(*on ? theme::Text() : theme::TextMuted()), text);
    if (pressed) *on = !*on;
    return pressed;
}

// ------------------------------------------------------------------ toolbar
const log::Level kLevels[4] = {log::Level::Debug, log::Level::Info, log::Level::Warn, log::Level::Error};

void DrawToolbar(LogPage& st) {
    // Row 1: search fills the width left of the channel filter.
    const float comboW = w::Px(200);
    ImGui::SetNextItemWidth(std::max(w::Px(120), ImGui::GetContentRegionAvail().x - comboW - w::GapSm()));
    if (w::SearchBox("logsearch", st.search, sizeof(st.search), "Search messages and channels")) st.filterDirty = true;
    w::SameRow();
    ImGui::SetNextItemWidth(comboW);
    const char* preview = st.channel == 0 ? "All channels" : st.channels[static_cast<size_t>(st.channel - 1)].c_str();
    if (w::BeginCombo("##channel", preview)) {
        if (w::ComboItem("All channels", st.channel == 0)) { st.channel = 0; st.filterDirty = true; }
        for (size_t i = 0; i < st.channels.size(); ++i) {
            const bool sel = st.channel == static_cast<int>(i) + 1;
            ImGui::PushID(static_cast<int>(i));
            if (w::ComboItem(st.channels[i].c_str(), sel)) { st.channel = static_cast<int>(i) + 1; st.filterDirty = true; }
            ImGui::PopID();
        }
        w::EndCombo();
    }
    w::VSpace(w::GapSm());

    // Row 2: level chips on the left, auto-scroll / copy / clear on the right (wraps when narrow).
    Refilter(st);
    float chipsW = 0.0f;
    for (int i = 0; i < 4; ++i) chipsW += ChipW(LevelName(kLevels[i]), st.counts[i]) + (i ? w::GapSm() : 0.0f);
    for (int i = 0; i < 4; ++i) {
        if (i) w::SameRow();
        if (LevelChip(LevelName(kLevels[i]), st.counts[i], LevelColor(kLevels[i]), &st.levels[i])) st.filterDirty = true;
    }
    const float rightW = w::ToggleW("Auto-scroll") + w::Gap() + w::ButtonW("Copy") + w::GapSm() + w::ButtonW("Clear");
    const float avail = ImGui::GetContentRegionAvail().x;
    if (chipsW + w::Gap() + rightW <= avail) {
        ImGui::SameLine(0.0f, w::Gap());
        w::AlignRight(rightW);
    } else {
        w::VSpace(w::GapSm());
    }
    ImGui::BeginGroup();
    if (w::Toggle("Auto-scroll", &st.autoScroll) && st.autoScroll) st.selected = -1;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Keep the newest line in view. Scrolling up pauses it.");
    ImGui::SameLine(0.0f, w::Gap());
    if (w::SecondaryButton("Copy")) {
        std::string all;
        for (int idx : st.filtered) {
            all += LineText(st.entries[static_cast<size_t>(idx)]);
            all += "\n";
        }
        ImGui::SetClipboardText(all.c_str());
        Toast(ToastKind::Success, "Copied %zu log lines", st.filtered.size());
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Copy every visible line");
    w::SameRow();
    if (w::SecondaryButton("Clear")) {
        st.clearedAt = st.entries.empty() ? NowSeconds() : st.entries.back().time;
        st.filterDirty = true;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Hide everything logged so far. The log file keeps it.");
    ImGui::EndGroup();
}

// ------------------------------------------------------------------ table
void DrawTable(LogPage& st) {
    Refilter(st);
    // The card fills the rest of the page; the table scrolls inside it.
    const float cardH = std::max(w::Px(160), ImGui::GetContentRegionAvail().y);
    w::BeginCard("##logcard", ImVec2(0.0f, cardH));
    const bool empty = st.filtered.empty();
    const float reserve = empty ? ImGui::GetTextLineHeight() + w::GapSm() : 0.0f;
    const float tableH = std::max(w::Px(96), ImGui::GetContentRegionAvail().y - reserve);

    ImGui::PushFont(theme::F().mono);
    const float cw = ImGui::CalcTextSize("0").x;
    ImGui::PopFont();
    const float padX2 = w::Px(w::tok::kSpace2) * 2.0f;
    if (w::BeginTable("##log", 4, ImGuiTableFlags_Resizable, tableH, true)) {
        w::TableColumn("Time", std::round(cw * 10.0f + padX2));
        w::TableColumn("Level", std::round(ImGui::CalcTextSize("Warning").x + padX2));
        w::TableColumn("Channel", w::Px(88));
        w::TableColumn("Message");
        w::TableHeaders();

        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(st.filtered.size()));
        while (clipper.Step()) {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                const int idx = st.filtered[static_cast<size_t>(row)];
                const log::Entry& e = st.entries[static_cast<size_t>(idx)];
                w::TableRow();
                ImGui::TableNextColumn();
                ImGui::PushID(idx);
                // Whole-row selectable underneath the cells (selection + context menu).
                const ImVec2 cp = ImGui::GetCursorPos();
                if (ImGui::Selectable("##row", st.selected == idx,
                                      ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap,
                                      ImVec2(0.0f, ImGui::GetTextLineHeight())))
                    st.selected = idx;
                const bool rowHovered = ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal);
                if (ImGui::BeginPopupContextItem("##ctx")) {
                    if (ImGui::MenuItem("Copy line")) ImGui::SetClipboardText(LineText(e).c_str());
                    if (ImGui::MenuItem("Copy message")) ImGui::SetClipboardText(e.text.c_str());
                    ImGui::EndPopup();
                }
                ImGui::SetCursorPos(cp);
                w::CellMono(FormatTime(e.time).c_str(), theme::TextMuted());
                ImGui::TableNextColumn();
                w::CellText(LevelName(e.level), LevelColor(e.level));
                ImGui::TableNextColumn();
                w::CellText(e.channel.c_str(), theme::TextMuted());
                ImGui::TableNextColumn();
                const char* nl = std::strchr(e.text.c_str(), '\n');
                const std::string first = nl ? std::string(e.text.c_str(), nl) : e.text;
                const ImVec4 tc = e.level == log::Level::Error ? theme::Bad() : e.level == log::Level::Warn ? theme::Warn() : theme::Text();
                const float colW = ImGui::GetContentRegionAvail().x;
                w::CellMono(first.c_str(), tc);
                if (rowHovered && (nl || ImGui::CalcTextSize(e.text.c_str()).x > colW)) {
                    if (ImGui::BeginTooltip()) {
                        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 48.0f);
                        ImGui::TextUnformatted(e.text.c_str());
                        ImGui::PopTextWrapPos();
                        ImGui::EndTooltip();
                    }
                }
                ImGui::PopID();
            }
        }

        // Stick to the bottom while auto-scroll is on; scrolling up pauses it, reaching the end resumes.
        const float wheel = ImGui::GetIO().MouseWheel;
        const bool atBottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 2.0f;
        ImGuiWindow* inner = ImGui::GetCurrentWindow();
        const bool dragging = ImGui::GetActiveID() == ImGui::GetWindowScrollbarID(inner, ImGuiAxis_Y);
        if (dragging) st.autoScroll = atBottom;   // dragging the scrollbar up pauses, dragging to the end resumes
        else if (ImGui::IsWindowHovered() && wheel > 0.0f && st.autoScroll) st.autoScroll = false;
        else if (ImGui::IsWindowHovered() && wheel < 0.0f && atBottom && !st.autoScroll) st.autoScroll = true;
        if (st.autoScroll) ImGui::SetScrollHereY(1.0f);
        w::EndTable();
    }
    if (empty) {
        w::VSpace(w::GapSm());
        w::Muted(st.entries.empty() ? "Nothing has been logged yet." : "No lines match the current filters.");
    }
    w::EndCard();
}

void DrawLog() {
    LogPage& st = St();
    Pull(st);
    DrawToolbar(st);
    w::VSpace(w::Gap());
    DrawTable(st);
}

} // namespace

void RegisterLogPage() {
    RegisterPage(Page{"log", "Log", "Tools", "Everything Paradox reports, newest at the bottom", &DrawLog, nullptr});
}

} // namespace sc::ui
