// Tools > Fields: browser for the game's own field-descriptor tables (name, type, offset, count per
// data-file section). Doubles as the "easy offsets" reference: every offset is shown in hex and can be
// copied.
//  - CVP (countries): pick a country to see live values; numeric fields are edited through
//    edits::SetRegionField (lockstep command, permission-checked).
//  - GMC (game rules, FEATURES_SPEC 2.8 F1): live values of the host settings block
//    (cheats_allowed_flags - 0x1C). Fields inside the two rule words at +0x20 / +0x24 are edited through
//    edits::SetCheatBits (words 3 / 4), limited to the whitelisted cheat bits; everything else, and in
//    particular cheats_allowed_flags (+0x1C), stays read-only.
//  - Feature signatures (2.8 F2): the signature groups added for the feature pages, with their resolved
//    values. Display only.
// The page never writes game memory itself.
#include "ui/ui.h"
#include "core/core.h"
#include "game/game.h"
#include "game/edits.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>
#include <cstring>

// Shared Game-page helpers (defined in page_game_overview.cpp).
namespace sc::ui::gp {
struct RegionRow {
    int         index = 0;
    uint16_t    cvp = 0;
    std::string name;
};
const std::vector<RegionRow>& Regions();
const std::string& RegionNameCached(int index);
bool RegionCombo(const char* id, int* region, float width, const char* noneLabel);
void MultiplayerNote();
void ReportEdit(bool ok, const std::string& why, const std::string& what);
bool ContainsNoCase(std::string_view hay, const char* needle);
} // namespace sc::ui::gp

namespace sc::ui {
void RegisterFieldsPage();

namespace {

// Signature groups added for the feature pages (FEATURES_SPEC section 8), in display order.
constexpr const char* kSigGroups[] = {"Cheats", "UnitMods", "Map", "SpawnTech", "Government", "Diplomacy"};
constexpr const char* kSigGroupLabels[] = {"Cheats", "Unit modifiers", "Map", "Spawning and technology", "Government", "Diplomacy"};
constexpr int kSigGroupCount = static_cast<int>(sizeof(kSigGroups) / sizeof(kSigGroups[0]));

// GMC: the two rule words Paradox may change (cheat words 3 and 4), relative to the settings block.
constexpr uint64_t kGmcSettingsOff = 0x1C;   // cheats_allowed_flags = block + 0x1C (never edited)
constexpr uint64_t kGmcWordsOff = 0x20;      // game_flags2 (+0x20) and game_flags3 (+0x24)

bool IsCvp(const std::string& s) { return _stricmp(s.c_str(), "CVP") == 0; }
bool IsGmc(const std::string& s) { return _stricmp(s.c_str(), "GMC") == 0; }
bool Numeric(int type) { return type == 1 || type == 2 || type == 3 || type == 5 || type == 6 || type == 7 || type == 8 || type == 9 || type == 10; }
bool IsInteger(int type) { return type == 1 || type == 2 || type == 5 || type == 6 || type == 7 || type == 9; }
size_t TypeSize(int type) {
    switch (type) {
    case 5: case 9: return 1;
    case 6: case 7: return 2;
    case 10: case 4: return 8;
    default: return 4;
    }
}

std::string FormatValue(int type, double v) {
    if (!std::isfinite(v)) return "n/a";
    if (type == 8) return v != 0.0 ? "on" : "off";
    if (IsInteger(type)) return w::Number(v, 0);
    const double a = std::fabs(v);
    if (a >= 1e9 && a < 1e15) return w::Number(v, 0);
    if (a != 0.0 && (a >= 1e15 || a < 1e-4)) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.6g", v);
        return buf;
    }
    if (type == 10 && a >= 1000.0) return w::Number(v, 2);
    // Fixed-point with trailing zeros trimmed; w::Fixed never prints "-0".
    std::string s = w::Fixed(v, 4);
    if (s.find('.') != std::string::npos) {
        while (!s.empty() && s.back() == '0') s.pop_back();
        if (!s.empty() && s.back() == '.') s.pop_back();
    }
    return s;
}

std::string OffsetText(uint64_t off) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%llX", static_cast<unsigned long long>(off));
    return buf;
}

// Whitelisted bits of a cheat word (edits::CheatBits), the only bits kSetCheatBits accepts.
uint32_t WhitelistMask(int word) {
    uint32_t m = 0;
    for (const edits::CheatBit& b : edits::CheatBits())
        if (b.word == word && !(b.singlePlayerOnly && game::IsMultiplayer())) m |= b.bit;
    return m;
}

// Where a GMC field lands in cheat words 3/4: word index and the bits it covers. false = not editable.
struct GmcTarget {
    int      word = -1;
    uint32_t mask = 0;    // bits of the word the field covers
    uint32_t edit = 0;    // of those, the bits Paradox may change (whitelist)
    int      shift = 0;   // value bit 0 = word bit 'shift' (numeric fields)
};
bool GmcEditTarget(const game::Field& f, GmcTarget& out) {
    if (!Numeric(f.type) || f.count != 1) return false;
    if (f.offset < kGmcWordsOff || f.offset >= kGmcWordsOff + 8) return false;
    const uint64_t rel = f.offset - kGmcWordsOff;
    uint64_t m64 = 0;
    if (f.type == 8) {
        m64 = static_cast<uint64_t>(f.mask) << (rel * 8);
        if (f.mask == 0 || (m64 >> (rel * 8)) != f.mask) return false;   // bits past the two words
    } else {
        const size_t sz = TypeSize(f.type);
        if (f.type == 3 || f.type == 10 || rel + sz > 8) return false;   // floats are never flag words
        m64 = (sz >= 8 ? ~0ull : ((1ull << (sz * 8)) - 1)) << (rel * 8);
    }
    const uint32_t lo = static_cast<uint32_t>(m64), hi = static_cast<uint32_t>(m64 >> 32);
    if ((lo != 0) == (hi != 0)) return false;   // empty or straddles both words
    out.word = lo ? edits::kWordGameFlags2 : edits::kWordGameFlags3;
    out.mask = lo ? lo : hi;
    out.shift = static_cast<int>((rel % 4) * 8);
    out.edit = out.mask & WhitelistMask(out.word);
    if (out.edit == 0) return false;
    if (f.type == 8 && out.edit != out.mask) return false;   // a bit field is all or nothing
    return true;
}

uintptr_t GmcBlock() {
    const uint64_t a = sigs::Get("cheats_allowed_flags");
    return a > kGmcSettingsOff ? static_cast<uintptr_t>(a - kGmcSettingsOff) : 0;
}

struct PageState {
    bool        init = false;
    std::string section;        // field section, or "" when a signature group is shown
    int         sigGroup = -1;  // index into kSigGroups, -1 = field section
    char        filter[96] = {};
    int         region = 0;

    std::vector<int> view;
    bool             viewDirty = true;
    std::string      viewFor;

    // live values (CVP: region record, GMC: settings block), element 0 of each field
    double               valuesAt = -1.0;
    std::string          valuesSection;
    int                  valuesFor = -1;
    std::vector<double>  values;
    std::vector<uint8_t> valueOk;

    // edit dialog
    int    editField = -1;
    int    editElement = 0;
    double editValue = 0.0;
    bool   editOn = false;
    bool   editLoaded = false;
};

PageState& St() {
    static PageState s;
    return s;
}

std::string ViewKey(const PageState& ps) { return ps.sigGroup >= 0 ? std::string("sig:") + kSigGroups[ps.sigGroup] : ps.section; }

uintptr_t LiveRecord(const PageState& ps) {
    if (IsCvp(ps.section)) return ps.region > 0 ? game::RegionPtr(ps.region) : 0;
    if (IsGmc(ps.section)) return GmcBlock();
    return 0;
}

void RefreshValues(PageState& ps, const std::vector<game::Field>& fields, bool force) {
    const double now = NowSeconds();
    if (!force && ps.valuesFor == ps.region && ps.valuesSection == ps.section && ps.valuesAt >= 0.0 && now - ps.valuesAt < 0.25 &&
        ps.values.size() == fields.size())
        return;
    ps.valuesAt = now;
    ps.valuesFor = ps.region;
    ps.valuesSection = ps.section;
    ps.values.assign(fields.size(), 0.0);
    ps.valueOk.assign(fields.size(), 0);
    const uintptr_t rec = LiveRecord(ps);
    if (!rec) return;
    for (size_t i = 0; i < fields.size(); ++i) {
        if (!Numeric(fields[i].type)) continue;
        double v = 0.0;
        if (game::ReadField(rec, fields[i], 0, v)) {
            ps.values[i] = v;
            ps.valueOk[i] = 1;
        }
    }
}

// ---------------------------------------------------------------- signatures (F2)
std::vector<const sigs::Sig*> GroupSigs(int group) {
    std::vector<const sigs::Sig*> out;
    if (group < 0 || group >= kSigGroupCount) return out;
    for (const sigs::Sig& s : sigs::All())
        if (s.group == kSigGroups[group]) out.push_back(&s);
    return out;
}

std::string SigValue(const sigs::Sig& s) {
    if (s.status != sigs::Status::Ok && s.status != sigs::Status::Manual) return "-";
    if (s.isValue) return OffsetText(s.result);
    const uintptr_t base = mem::Game().base;
    if (base && s.result >= base) return OffsetText(s.result - base);
    return OffsetText(s.result);
}

ImVec4 SigColor(sigs::Status st) {
    switch (st) {
    case sigs::Status::Ok: return theme::Good();
    case sigs::Status::Manual: return theme::Info();
    case sigs::Status::Unresolved: return theme::TextMuted();
    default: return theme::Bad();
    }
}

void BuildSigView(PageState& ps, const std::vector<const sigs::Sig*>& list, const ImGuiTableSortSpecs* specs) {
    ps.view.clear();
    for (size_t i = 0; i < list.size(); ++i) {
        const sigs::Sig& s = *list[i];
        if (ps.filter[0] && !gp::ContainsNoCase(s.name, ps.filter) && !gp::ContainsNoCase(s.desc, ps.filter) &&
            !gp::ContainsNoCase(SigValue(s), ps.filter))
            continue;
        ps.view.push_back(static_cast<int>(i));
    }
    if (!specs || specs->SpecsCount == 0) return;
    const ImGuiTableColumnSortSpecs& sp = specs->Specs[0];
    const bool asc = sp.SortDirection != ImGuiSortDirection_Descending;
    std::stable_sort(ps.view.begin(), ps.view.end(), [&](int ia, int ib) {
        const sigs::Sig& a = *list[static_cast<size_t>(ia)];
        const sigs::Sig& b = *list[static_cast<size_t>(ib)];
        int c = 0;
        switch (sp.ColumnIndex) {
        case 0: c = _stricmp(a.name.c_str(), b.name.c_str()); break;
        case 1: c = static_cast<int>(a.status) - static_cast<int>(b.status); break;
        case 2: c = a.result < b.result ? -1 : a.result > b.result ? 1 : 0; break;
        default: break;
        }
        if (c == 0) c = ia - ib;
        return asc ? c < 0 : c > 0;
    });
}

// ---------------------------------------------------------------- field view
void BuildView(PageState& ps, const std::vector<game::Field>& fields, const ImGuiTableSortSpecs* specs) {
    ps.view.clear();
    for (size_t i = 0; i < fields.size(); ++i) {
        const game::Field& f = fields[i];
        if (ps.filter[0] && !gp::ContainsNoCase(f.name, ps.filter) && !gp::ContainsNoCase(OffsetText(f.offset), ps.filter) &&
            !gp::ContainsNoCase(game::FieldTypeName(f.type), ps.filter))
            continue;
        ps.view.push_back(static_cast<int>(i));
    }
    if (!specs || specs->SpecsCount == 0) return;
    const ImGuiTableColumnSortSpecs& sp = specs->Specs[0];
    const bool asc = sp.SortDirection != ImGuiSortDirection_Descending;
    std::stable_sort(ps.view.begin(), ps.view.end(), [&](int ia, int ib) {
        const game::Field& a = fields[static_cast<size_t>(ia)];
        const game::Field& b = fields[static_cast<size_t>(ib)];
        int c = 0;
        switch (sp.ColumnIndex) {
        case 0: c = _stricmp(a.name.c_str(), b.name.c_str()); break;
        case 1: c = a.type - b.type; break;
        case 2: c = a.offset < b.offset ? -1 : a.offset > b.offset ? 1 : (a.mask < b.mask ? -1 : a.mask > b.mask ? 1 : 0); break;
        case 3: c = a.count < b.count ? -1 : a.count > b.count ? 1 : 0; break;
        default: break;
        }
        if (c == 0) c = ia - ib;   // table order
        return asc ? c < 0 : c > 0;
    });
}

std::string TableAsText(const PageState& ps, const std::vector<game::Field>& fields) {
    const game::Version v = game::GameVersion();
    std::string out = "// " + ps.section + " field offsets (Supreme Ruler 2030 " + std::to_string(v.major) + "." + std::to_string(v.minor) +
                      "." + std::to_string(v.build) + ")\n";
    char line[256];
    for (int idx : ps.view) {
        if (idx < 0 || static_cast<size_t>(idx) >= fields.size()) continue;
        const game::Field& f = fields[static_cast<size_t>(idx)];
        std::snprintf(line, sizeof(line), "%-32s %-8s %-10s count=%u%s\n", f.name.c_str(), game::FieldTypeName(f.type).c_str(),
                      OffsetText(f.offset).c_str(), f.count, f.type == 8 ? (" mask=" + OffsetText(f.mask)).c_str() : "");
        out += line;
    }
    return out;
}

std::string SigsAsText(const PageState& ps, const std::vector<const sigs::Sig*>& list) {
    std::string out = std::string("// ") + kSigGroupLabels[ps.sigGroup] + " signatures (RVA or value)\n";
    char line[256];
    for (int idx : ps.view) {
        if (idx < 0 || static_cast<size_t>(idx) >= list.size()) continue;
        const sigs::Sig& s = *list[static_cast<size_t>(idx)];
        std::snprintf(line, sizeof(line), "%-36s %-12s %s\n", s.name.c_str(), SigValue(s).c_str(), sigs::StatusName(s.status));
        out += line;
    }
    return out;
}

// ---------------------------------------------------------------- source card
void SelectSection(PageState& ps, const std::string& section, int sigGroup) {
    if (ps.section == section && ps.sigGroup == sigGroup) return;
    ps.section = section;
    ps.sigGroup = sigGroup;
    ps.viewDirty = true;
    ps.editField = -1;
    ps.valuesAt = -1.0;
}

void DrawSource(PageState& ps, const std::vector<game::Field>& fields) {
    const std::vector<std::string>& sections = game::Sections();
    w::BeginCard("##fields_source");
    w::CardHeader("Source", ps.sigGroup >= 0 ? "signature group" : "field table of the game's data files");
    w::BeginForm("##fields_form");

    w::FormRow("Table");
    std::string preview = ps.sigGroup >= 0 ? std::string(kSigGroupLabels[ps.sigGroup]) + " signatures" : ps.section;
    if (w::BeginCombo("##section", preview.c_str(), ImGuiComboFlags_HeightLarge)) {
        ImGui::PushFont(theme::F().small);
        w::Muted("Field tables");
        ImGui::PopFont();
        for (const std::string& s : sections) {
            if (s.empty()) continue;
            const size_t n = game::Fields(s).size();
            if (n == 0) continue;
            char lbl[128];
            std::snprintf(lbl, sizeof(lbl), "%s (%zu fields)##sec_%s", s.c_str(), n, s.c_str());
            if (w::ComboItem(lbl, ps.sigGroup < 0 && s == ps.section)) SelectSection(ps, s, -1);
        }
        w::VSpace(w::GapSm());
        ImGui::PushFont(theme::F().small);
        w::Muted("Feature signatures");
        ImGui::PopFont();
        for (int g = 0; g < kSigGroupCount; ++g) {
            char lbl[128];
            std::snprintf(lbl, sizeof(lbl), "%s (%zu)##sig_%s", kSigGroupLabels[g], GroupSigs(g).size(), kSigGroups[g]);
            if (w::ComboItem(lbl, ps.sigGroup == g)) SelectSection(ps, ps.section, g);
        }
        w::EndCombo();
    }

    if (ps.sigGroup >= 0) {
        const std::vector<const sigs::Sig*> list = GroupSigs(ps.sigGroup);
        int ok = 0;
        for (const sigs::Sig* s : list) ok += (s->status == sigs::Status::Ok || s->status == sigs::Status::Manual) ? 1 : 0;
        char v[64];
        std::snprintf(v, sizeof(v), "%d of %zu", ok, list.size());
        w::FormText("Resolved", v, ok == static_cast<int>(list.size()) ? theme::Good() : theme::Warn());
        w::EndForm();
        w::VSpace(w::GapSm());
        w::Caption("Addresses are relative to the game module (RVA); value entries show the value itself. Features whose "
                   "signatures do not resolve grey themselves out. Tools > Offsets lists every signature.");
        w::EndCard();
        return;
    }

    const bool cvp = IsCvp(ps.section), gmc = IsGmc(ps.section);
    if (cvp) {
        w::FormRow("Country");
        if (gp::RegionCombo("##fieldregion", &ps.region, 0.0f, "None (offsets only)")) RefreshValues(ps, fields, true);
        if (ps.region > 0) {
            const uintptr_t rec = game::RegionPtr(ps.region);
            w::KeyValue("Record address", "%s", w::Hex(rec).c_str());
        }
    } else if (gmc) {
        const uintptr_t blk = GmcBlock();
        if (blk) w::KeyValue("Settings block", "%s", w::Hex(blk).c_str());
        else w::FormText("Settings block", "unavailable (cheats_allowed_flags did not resolve)", theme::Warn());
    }
    w::EndForm();
    w::VSpace(w::GapSm());
    if (cvp) {
        w::Caption("Offsets are relative to the start of a country record. Pick a country to see live values. Numeric fields "
                   "can be edited and go through the same synchronised edit path as every other page.");
    } else if (gmc) {
        w::Caption("Game rules of the running scenario. Fields in the two rule words at +0x20 and +0x24 can be edited where "
                   "Paradox manages the bit (the Cheats page whitelist); they change on every PC at the same game minute. "
                   "Every other rule, including the cheats-allowed flag at +0x1C, is read-only.");
    } else {
        w::Caption("Read-only reference. Offsets are relative to this section's own record type.");
    }
    if (cvp && ps.region > 0) {
        w::VSpace(w::GapSm());
        gp::MultiplayerNote();
    }
    w::EndCard();
}

// ---------------------------------------------------------------- edit dialog
bool CanEdit(const PageState& ps, const game::Field& f, std::string* why, GmcTarget* gt) {
    if (IsCvp(ps.section)) {
        if (ps.region <= 0 || !Numeric(f.type)) return false;
        return edits::Allowed(edits::kCatCountries, edits::Rule::Own, ps.region, why);
    }
    if (IsGmc(ps.section)) {
        GmcTarget t;
        if (!GmcEditTarget(f, t)) return false;
        if (gt) *gt = t;
        return edits::Allowed(edits::kCatCheats, edits::Rule::Host, 0, why);
    }
    return false;
}

void DrawEditDialog(PageState& ps, const std::vector<game::Field>& fields) {
    if (ps.editField < 0 || static_cast<size_t>(ps.editField) >= fields.size()) return;
    const game::Field& f = fields[static_cast<size_t>(ps.editField)];
    if (!w::BeginDialog("##editfield", f.name.c_str(), w::Px(480))) return;
    const bool gmc = IsGmc(ps.section);
    GmcTarget gt;
    std::string why;
    const bool allowed = CanEdit(ps, f, &why, &gt);
    const uintptr_t rec = LiveRecord(ps);

    char where[192];
    if (gmc)
        std::snprintf(where, sizeof(where), "Game rules, %s at +%s, cheat word %s", game::FieldTypeName(f.type).c_str(),
                      OffsetText(f.offset).c_str(), edits::CheatWordName(gt.word));
    else
        std::snprintf(where, sizeof(where), "%s, %s at +%s", gp::RegionNameCached(ps.region).c_str(), game::FieldTypeName(f.type).c_str(),
                      OffsetText(f.offset).c_str());
    w::DialogText(where);
    w::VSpace(w::Gap());

    const int count = static_cast<int>(std::max<uint32_t>(1, f.count));
    w::BeginForm("##editform");
    if (count > 1) {
        w::FormRow("Element", "Index into the field's array");
        if (w::InputInt("##elem", &ps.editElement, 0, count - 1)) ps.editLoaded = false;
        ps.editElement = std::clamp(ps.editElement, 0, count - 1);
    }
    double cur = 0.0;
    const bool curOk = rec && game::ReadField(rec, f, ps.editElement, cur);
    if (!ps.editLoaded && curOk) {
        ps.editValue = cur;
        ps.editOn = cur != 0.0;
        ps.editLoaded = true;
    }
    w::FormText("Current", curOk ? FormatValue(f.type, cur).c_str() : "unknown", curOk ? ImVec4(0, 0, 0, 0) : theme::TextMuted());
    w::FormRow("New value");
    if (f.type == 8) {
        w::Toggle(ps.editOn ? "On###nv" : "Off###nv", &ps.editOn);
    } else {
        w::InputNumber("##newv", &ps.editValue, IsInteger(f.type) ? 0 : f.type == 10 ? 2 : 4);
    }
    w::EndForm();
    if (gmc && f.type != 8 && gt.edit != gt.mask) {
        w::VSpace(w::GapSm());
        const std::string note = "Only the bits Paradox manages change (" + OffsetText(gt.edit >> gt.shift) + "); the others keep their value.";
        w::Caption(note.c_str());
    }
    if (!allowed && !why.empty()) {
        w::VSpace(w::GapSm());
        w::Caption(why.c_str());
    }

    const w::DialogResult res = w::DialogActions("Apply");
    if (res == w::DialogResult::Confirm && allowed) {
        std::string err;
        bool ok = false;
        std::string what;
        if (gmc) {
            uint32_t value = 0;
            if (f.type == 8) value = ps.editOn ? gt.edit : 0u;
            else value = (static_cast<uint32_t>(std::llround(std::clamp(ps.editValue, 0.0, 4294967295.0))) << gt.shift) & gt.edit;
            ok = edits::SetCheatBits(gt.word, gt.edit, value, &err);
            what = "Game rule " + f.name + " set to " + (f.type == 8 ? std::string(ps.editOn ? "on" : "off") : FormatValue(f.type, ps.editValue));
        } else {
            double v = f.type == 8 ? (ps.editOn ? 1.0 : 0.0) : ps.editValue;
            if (IsInteger(f.type)) v = std::round(v);
            ok = edits::SetRegionField(ps.region, f.name, ps.editElement, v, &err);
            what = f.name;
            if (count > 1) what += "[" + std::to_string(ps.editElement) + "]";
            what += " of " + gp::RegionNameCached(ps.region) + " set to " + FormatValue(f.type, v);
        }
        gp::ReportEdit(ok, err, what);
        if (ok) ps.valuesAt = -1.0;
    }
    w::EndDialog();
}

// ---------------------------------------------------------------- table card
void ToolRow(PageState& ps, bool canCopy, const char* hint, bool* copy) {
    const float copyW = w::ButtonW("Copy list");
    ImGui::SetNextItemWidth(std::max(w::Px(160), ImGui::GetContentRegionAvail().x - copyW - w::GapSm()));
    if (w::SearchBox("##fieldfilter", ps.filter, sizeof(ps.filter), hint)) ps.viewDirty = true;
    w::SameRow();
    ImGui::BeginDisabled(!canCopy);
    *copy = w::SecondaryButton("Copy list");
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Copy the visible rows as plain text");
    w::VSpace(w::GapSm());
}

void CopyOnClick(const std::string& text, const char* what) {
    if (!ImGui::IsItemHovered()) return;
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImGui::SetTooltip("%s (click to copy)", text.c_str());
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        ImGui::SetClipboardText(text.c_str());
        Toast(ToastKind::Info, "Copied %s", what);
    }
}

void DrawSigTable(PageState& ps, float tableH) {
    const std::vector<const sigs::Sig*> list = GroupSigs(ps.sigGroup);
    bool copy = false;
    ToolRow(ps, ps.viewFor == ViewKey(ps), "Filter by name, value or description", &copy);
    if (copy) {
        ImGui::SetClipboardText(SigsAsText(ps, list).c_str());
        Toast(ToastKind::Success, "Copied %zu signatures", ps.view.size());
    }
    // Narrow: the description moves into the name's tooltip.
    const bool wide = ImGui::GetContentRegionAvail().x >= w::Px(640);
    if (w::BeginTable(wide ? "##sigs" : "##sigs_narrow", wide ? 4 : 3, ImGuiTableFlags_Sortable, tableH, true)) {
        w::TableColumn("Name", -1.3f, w::Align::Left, ImGuiTableColumnFlags_DefaultSort);
        w::TableColumn("Status", w::Px(96));
        w::TableColumn("RVA or value", w::Px(120), w::Align::Right);
        if (wide) w::TableColumn("Description", -2.0f, w::Align::Left, ImGuiTableColumnFlags_NoSort);
        w::TableHeaders();
        ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs();
        if (ps.viewDirty || ps.viewFor != ViewKey(ps) || (specs && specs->SpecsDirty)) {
            BuildSigView(ps, list, specs);
            ps.viewDirty = false;
            ps.viewFor = ViewKey(ps);
            if (specs) specs->SpecsDirty = false;
        }
        for (size_t vi = 0; vi < ps.view.size(); ++vi) {
            const sigs::Sig& s = *list[static_cast<size_t>(ps.view[vi])];
            ImGui::PushID(s.name.c_str());
            w::TableRow();
            ImGui::TableNextColumn();
            w::CellMono(s.name.c_str());
            if (!wide && ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n%s", s.name.c_str(), s.desc.empty() ? "No description" : s.desc.c_str());
            ImGui::TableNextColumn();
            w::CellText(sigs::StatusName(s.status), SigColor(s.status));
            if (!s.error.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", s.error.c_str());
            ImGui::TableNextColumn();
            const std::string val = SigValue(s);
            w::CellMono(val.c_str(), theme::Accent());
            if (val != "-") CopyOnClick(val, s.name.c_str());
            if (wide) {
                ImGui::TableNextColumn();
                w::CellText(s.desc.empty() ? "-" : s.desc.c_str(), theme::TextMuted());
            }
            ImGui::PopID();
        }
        w::EndTable();
    }
    w::VSpace(w::GapSm());
    if (list.empty()) {
        w::Caption("No signatures of this group are loaded. Check data/sigs.ini.");
    } else if (ps.view.empty()) {
        w::Caption("No signature matches the filter.");
    } else {
        char line[96];
        std::snprintf(line, sizeof(line), "%zu of %zu signatures. Click a value to copy it.", ps.view.size(), list.size());
        w::Caption(line);
    }
}

void DrawFieldTable(PageState& ps, const std::vector<game::Field>& fields, float tableH) {
    bool copy = false;
    ToolRow(ps, ps.viewFor == ViewKey(ps), "Filter by name, type or offset", &copy);
    if (copy) {
        ImGui::SetClipboardText(TableAsText(ps, fields).c_str());
        Toast(ToastKind::Success, "Copied %zu %s field offsets", ps.view.size(), ps.section.c_str());
    }

    const bool live = (IsCvp(ps.section) && ps.region > 0) || (IsGmc(ps.section) && GmcBlock() != 0);
    if (live) RefreshValues(ps, fields, false);
    // Edit buttons only where something is editable; those tables use normal (control-height) rows.
    bool anyEdit = false;
    if (live)
        for (const game::Field& f : fields) {
            GmcTarget gt;
            if (IsCvp(ps.section) ? Numeric(f.type) : GmcEditTarget(f, gt)) { anyEdit = true; break; }
        }
    // Narrow: count and mask move into the name's tooltip so the live value keeps its width.
    const bool wide = ImGui::GetContentRegionAvail().x >= w::Px(720);
    const int cols = (wide ? 5 : 3) + (live ? 1 : 0) + (anyEdit ? 1 : 0);
    const bool dense = !anyEdit;
    bool openEdit = false;
    const std::string tid = std::string(live ? (anyEdit ? "##fields_edit" : "##fields_live") : "##fields") + (wide ? "" : "_n");
    if (w::BeginTable(tid.c_str(), cols, ImGuiTableFlags_Sortable, tableH, dense)) {
        w::TableColumn("Name", -1.6f, w::Align::Left);
        w::TableColumn("Type", -0.6f);
        w::TableColumn("Offset", -0.7f, w::Align::Right, ImGuiTableColumnFlags_DefaultSort);
        if (wide) {
            w::TableColumn("Count", w::Px(56), w::Align::Right);
            w::TableColumn("Mask", -0.7f, w::Align::Right, ImGuiTableColumnFlags_NoSort);
        }
        if (live) w::TableColumn("Value", -1.0f, w::Align::Right, ImGuiTableColumnFlags_NoSort);
        if (anyEdit) w::TableColumn("##edit", w::ButtonW("Edit"), w::Align::Left, ImGuiTableColumnFlags_NoSort);
        w::TableHeaders();

        ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs();
        if (ps.viewDirty || ps.viewFor != ViewKey(ps) || (specs && specs->SpecsDirty)) {
            BuildView(ps, fields, specs);
            ps.viewDirty = false;
            ps.viewFor = ViewKey(ps);
            if (specs) specs->SpecsDirty = false;
        }

        const float rowH = dense ? w::Px(28) : w::ControlH() + w::Px(w::tok::kSpace1) * 2.0f;
        ImGuiListClipper clip;
        clip.Begin(static_cast<int>(ps.view.size()), rowH);
        while (clip.Step()) {
            for (int vi = clip.DisplayStart; vi < clip.DisplayEnd; ++vi) {
                const int idx = ps.view[static_cast<size_t>(vi)];
                if (idx < 0 || static_cast<size_t>(idx) >= fields.size()) continue;
                const game::Field& f = fields[static_cast<size_t>(idx)];
                w::TableRow();
                ImGui::PushID(idx);

                ImGui::TableNextColumn();
                w::CellMono(f.name.c_str());
                if (ImGui::IsItemHovered() && (f.rawName != f.name || !wide)) {
                    std::string tip = f.name;
                    if (f.rawName != f.name) tip += "\nRaw name in the table: " + f.rawName;
                    if (!wide) {
                        tip += "\nCount " + std::to_string(f.count);
                        if (f.type == 8 || f.mask) tip += ", mask " + OffsetText(f.mask);
                    }
                    ImGui::SetTooltip("%s", tip.c_str());
                }

                ImGui::TableNextColumn();
                w::CellText(game::FieldTypeName(f.type).c_str(), theme::TextMuted());

                ImGui::TableNextColumn();
                const std::string off = OffsetText(f.offset);
                w::CellMono(off.c_str(), theme::Accent());
                CopyOnClick(ps.section + " + " + off, ("offset of " + f.name).c_str());

                if (wide) {
                    ImGui::TableNextColumn();
                    w::CellMono(std::to_string(f.count).c_str(), f.count > 1 ? theme::Text() : theme::TextMuted());
                    ImGui::TableNextColumn();
                    if (f.type == 8 || f.mask) w::CellMono(OffsetText(f.mask).c_str(), theme::TextMuted());
                }

                if (live) {
                    ImGui::TableNextColumn();
                    const bool ok = static_cast<size_t>(idx) < ps.valueOk.size() && ps.valueOk[static_cast<size_t>(idx)];
                    std::string val = ok ? FormatValue(f.type, ps.values[static_cast<size_t>(idx)]) : std::string(f.type == 4 ? "text" : "-");
                    if (ok && f.count > 1) val += " [0]";
                    w::CellMono(val.c_str(), ok ? theme::Text() : theme::TextMuted());
                }
                if (anyEdit) {
                    ImGui::TableNextColumn();
                    GmcTarget gt;
                    const bool editable = IsCvp(ps.section) ? Numeric(f.type) : GmcEditTarget(f, gt);
                    if (editable) {
                        std::string why;
                        const bool allowed = CanEdit(ps, f, &why, nullptr);
                        ImGui::BeginDisabled(!allowed);
                        if (w::SecondaryButton("Edit", ImVec2(-FLT_MIN, 0.0f))) {
                            ps.editField = idx;
                            ps.editElement = 0;
                            ps.editLoaded = false;
                            openEdit = true;
                        }
                        ImGui::EndDisabled();
                        if (!allowed && !why.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                            ImGui::SetTooltip("%s", why.c_str());
                    }
                }
                ImGui::PopID();
            }
        }
        w::EndTable();
    }
    if (openEdit) ImGui::OpenPopup("##editfield");
    DrawEditDialog(ps, fields);

    w::VSpace(w::GapSm());
    if (fields.empty()) {
        w::Caption("This section has no descriptors in this game build.");
    } else if (ps.view.empty()) {
        w::Caption("No field matches the filter.");
    } else {
        char line[96];
        std::snprintf(line, sizeof(line), "%zu of %zu fields. Click an offset to copy it.", ps.view.size(), fields.size());
        w::Caption(line);
    }
}

void DrawFields() {
    PageState& ps = St();
    const std::vector<std::string>& sections = game::Sections();
    if (sections.empty()) {
        w::BeginCard("##fields_empty");
        w::EmptyState("No field tables", "The game's field-descriptor tables could not be read. Check the field_tables signature in Tools > Offsets.");
        w::EndCard();
        return;
    }
    if (!ps.init || ps.section.empty()) {
        ps.init = true;
        ps.section = "CVP";
        bool found = false;
        for (const std::string& s : sections) found = found || IsCvp(s);
        if (!found) ps.section = sections.front();
        const int p = game::PlayerRegion();
        ps.region = game::RegionActive(p) ? p : 0;
    }
    if (ps.region > 0 && !game::RegionActive(ps.region)) ps.region = 0;
    DrawSource(ps, game::Fields(ps.section));
    w::CardGap();

    // The table fills the rest of the page (at least a useful minimum); the card around it adds its
    // padding, the tool row above and the count line below.
    const float chrome = w::Pad() * 2.0f + w::ControlH() + w::GapSm() * 2.0f + ImGui::GetTextLineHeight();
    const float tableH = std::max(w::Px(280), ImGui::GetContentRegionAvail().y - chrome);
    w::BeginCard("##fields_table");
    // DrawSource may switch the section; re-fetch so the table matches the combo.
    if (ps.sigGroup >= 0) DrawSigTable(ps, tableH);
    else DrawFieldTable(ps, game::Fields(ps.section), tableH);
    w::EndCard();
}

bool FieldsAvailable() { return game::InGame() && game::Caps().read; }

} // namespace

void RegisterFieldsPage() {
    RegisterPage(Page{"fields", "Fields", "Game", "Raw game fields and feature signatures", &DrawFields, &FieldsAvailable});
}

} // namespace sc::ui
