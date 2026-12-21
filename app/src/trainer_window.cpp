// The trainer window: layout follows docs/platform/mockup (game page, attached state) on the
// Paradox UI kit's 4 px grid. Every row uses the same four columns inside its card:
//
//   | label (name, badges, description, error) | control | live value | hotkey chip |
//
// All positions are computed (no ImGui auto layout inside rows), so the columns line up across
// cards and nothing overlaps at the minimum window size.
#include "trainer_window.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string_view>

#include "core/keys.h"
#include "imgui_internal.h"
#include "kit/kit.h"

#ifndef PARADOX_APP_VERSION
#define PARADOX_APP_VERSION "0.1.0"
#endif

namespace paradox::app {
namespace w = ui::w;
namespace th = ui::theme;

namespace {

std::string u8(const std::filesystem::path& p)
{
    const std::u8string s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

// "test-target/trainer.json": enough to recognise the file without showing a full local path.
std::string shortFileLabel(const std::filesystem::path& p)
{
    const std::string parent = u8(p.parent_path().filename());
    return parent.empty() ? u8(p.filename()) : parent + "/" + u8(p.filename());
}

float SmallPx() { return w::FontPx(th::F().smallText); }

// Height of 'text' wrapped at 'width' in font f.
float WrappedH(ImFont* f, const std::string& text, float width)
{
    if (text.empty()) return 0.0f;
    return f->CalcTextSizeA(w::FontPx(f), FLT_MAX, width, text.c_str()).y;
}

void DrawWrapped(ImDrawList* dl, ImFont* f, ImVec2 pos, ImVec4 color, const std::string& text, float width)
{
    dl->AddText(f, w::FontPx(f), ImVec2(std::round(pos.x), std::round(pos.y)), w::Col(color), text.c_str(), nullptr, width);
}

std::string joinNames(const std::vector<std::string>& names)
{
    std::string s;
    for (size_t i = 0; i < names.size(); ++i) {
        if (i) s += (i + 1 == names.size()) ? " and " : ", ";
        s += names[i];
    }
    return s;
}

// Whether 'text' contains 'part', whatever the case of its letters.
bool containsText(const std::string& text, const char* part)
{
    const std::string_view p(part);
    auto same = [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); };
    return std::search(text.begin(), text.end(), p.begin(), p.end(), same) != text.end();
}

std::string capitalized(std::string s)
{
    if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') s[0] = static_cast<char>(s[0] - 'a' + 'A');
    return s;
}

}  // namespace

// ============================================================================ lifetime
TrainerWindow::TrainerWindow(WindowOptions opt) : opt_(std::move(opt)) {}

TrainerWindow::~TrainerWindow() { close(); }

bool TrainerWindow::open(const std::filesystem::path& cheatFile)
{
    close();
    EngineOptions eo;
    eo.cheatFile = cheatFile;
    eo.pid = opt_.pid;
    eo.hotkeys = opt_.hotkeys;
    auto eng = std::make_unique<Engine>(eo);
    eng->start();   // false for a file with errors: the window then lists them
    engine_ = std::move(eng);
    file_ = cheatFile;
    const CheatFile& cf = engine_->file();
    menu_ = MenuModel::build(cf);
    rows_.assign(cf.cheats.size(), RowUi{});
    valueIndex_.clear();
    for (size_t i = 0; i < cf.values.size(); ++i) valueIndex_[cf.values[i].name] = i;
    lastStatus_ = lastValues_ = -1;
    poll(true);
    loadSettings();
    poll(true);
    return true;
}

void TrainerWindow::close()
{
    captureIndex_ = -1;
    if (engine_) {
        engine_->stop();   // unfreezes, restores patches, removes hotkeys
        engine_.reset();
    }
    menu_ = MenuModel{};
    status_ = EngineStatus{};
    values_.clear();
    rows_.clear();
    settings_ = GameSettings{};
    settingsFile_.clear();
    settingsError_.clear();
    pending_ = Pending{};
    wasAttached_ = false;
    armedPeak_ = 0;
    restoreNote_.clear();
    pinnedCard_ = CardModel{};
    pinFlip_.clear();
    soundBaseValid_ = false;
}

std::string TrainerWindow::windowTitle() const
{
    if (!engine_) return "Paradox";
    const std::string& name = engine_->file().game.name;
    return name.empty() ? "Paradox" : "Paradox - " + name;
}

bool TrainerWindow::takeOpenRequest()
{
    const bool r = openRequested_;
    openRequested_ = false;
    return r;
}

// ============================================================================ settings
void TrainerWindow::loadSettings()
{
    settings_ = GameSettings{};
    settingsFile_.clear();
    settingsError_.clear();
    pinnedCard_ = CardModel{};
    const CheatFile& cf = engine_->file();
    if (cf.game.id.empty()) return;
    settingsFile_ = gameSettingsPath(opt_.settingsRoot, cf.game.id);
    std::string err;
    if (!loadGameSettings(settingsFile_, settings_, &err)) settingsError_ = err;
    settings_.comment = "Paradox settings for " + (cf.game.name.empty() ? cf.game.id : cf.game.name);
    std::map<std::string, std::string> fileKeys;
    for (const Cheat& c : cf.cheats) fileKeys[c.id] = c.hotkey;
    const HotkeyPlan plan = planHotkeys(fileKeys, settings_);
    for (const std::string& id : plan.clear) engine_->setHotkey(id, "");
    for (const auto& [id, key] : plan.set) {
        const CommandResult r = engine_->setHotkey(id, key);
        if (!r.ok)
            for (size_t i = 0; i < cf.cheats.size(); ++i)
                if (cf.cheats[i].id == id) setRowError(i, "Your saved hotkey " + key + " is not used: " + r.message, 12.0);
    }
    syncPinned();
    status_ = engine_->status();
    armRemembered();
}

void TrainerWindow::syncPinned() { pinnedCard_ = menu_.pinnedCard(settings_.pinned); }

void TrainerWindow::saveSettings()
{
    if (settingsFile_.empty()) return;
    std::string err;
    if (!saveGameSettings(settingsFile_, settings_, &err)) settingsError_ = "Cannot save settings: " + err;
    else settingsError_.clear();
}

void TrainerWindow::setRememberCheats(bool on)
{
    settings_.rememberCheats = on;
    settings_.restore.clear();
    if (on && engine_) {
        for (size_t i = 0; i < status_.cheats.size(); ++i) {
            const CheatState& c = status_.cheats[i];
            const RowModel* row = menu_.findRow(c.id);
            if (row && row->control == Control::Toggle && isOn(c)) settings_.restore[c.id] = "on";
        }
    }
    saveSettings();
}

bool TrainerWindow::isOn(const CheatState& c) { return (c.available && c.on) || (c.armable && c.armed); }

// Sets the remembered switches up again; the engine turns each on as soon as its cheat can run.
void TrainerWindow::armRemembered()
{
    if (!engine_ || !settings_.rememberCheats) return;
    bool again = true;
    while (again) {   // again: a cheat that needs another one goes after it
        again = false;
        for (const auto& [id, v] : settings_.restore) {
            const RowModel* row = v == "on" ? menu_.findRow(id) : nullptr;
            const CheatState* cs = row && row->control == Control::Toggle ? cheatState(row->cheatIndex) : nullptr;
            if (!cs || isOn(*cs) || (!cs->available && !cs->armable)) continue;
            const auto acc = settings_.warningsAccepted.find(id);
            if (!row->warning.empty() && (acc == settings_.warningsAccepted.end() || !acc->second)) continue;
            if (cs->available ? engine_->toggle(id, true).ok : engine_->arm(id, true).ok) again = true;
        }
        if (again) status_ = engine_->status();
    }
    muteSound();
}

void TrainerWindow::syncRemember()
{
    if (!engine_) return;
    const bool attached = status_.state == EngineState::Attached && !status_.cheatsBlocked;
    const bool changed = attached != wasAttached_;
    wasAttached_ = attached;
    // Say it once when the last of the cheats set up beforehand has come on.
    const auto armed = static_cast<int>(std::count_if(status_.cheats.begin(), status_.cheats.end(), [](const CheatState& c) { return c.armed; }));
    if (attached) armedPeak_ = std::max(armedPeak_, armed);
    if (attached && armed == 0 && armedPeak_ > 0) {
        restoreNote_ = "Ready: " + std::to_string(armedPeak_) + (armedPeak_ == 1 ? " cheat" : " cheats") + " you set up before " + (armedPeak_ == 1 ? "is" : "are") + " in the game now.";
        restoreNoteUntil_ = ImGui::GetTime() + 8.0;
        muteSound();
    }
    if (armed == 0 || !attached) armedPeak_ = attached ? 0 : armed;
    if (!settings_.rememberCheats) return;
    if (changed) {   // the game came or went, which turns every switch off
        armRemembered();
        return;   // the list follows the switches from the next poll on
    }
    std::map<std::string, std::string> next = settings_.restore;
    for (const CheatState& c : status_.cheats) {
        const RowModel* row = menu_.findRow(c.id);
        if (!row || row->control != Control::Toggle || (!c.available && !c.armable)) continue;   // unavailable ones keep their entry
        if (isOn(c)) next[c.id] = "on";
        else next.erase(c.id);
    }
    if (next != settings_.restore) {
        settings_.restore = std::move(next);
        saveSettings();
    }
}

// ============================================================================ state
void TrainerWindow::poll(bool force)
{
    if (!engine_) return;
    now_ = ImGui::GetTime();
    if (force || now_ - lastStatus_ >= 0.1) {
        status_ = engine_->status();
        lastStatus_ = now_;
        syncRemember();
    }
    if (force || now_ - lastValues_ >= 0.25) {   // live values 4 times a second
        values_ = engine_->readValues();
        lastValues_ = now_;
    }
}

void TrainerWindow::pollNow() { poll(true); }

bool TrainerWindow::attached() const { return engine_ && status_.state == EngineState::Attached; }

bool TrainerWindow::settled() const
{
    if (!engine_) return true;
    return status_.state != EngineState::Waiting && status_.state != EngineState::Stopped;
}

const CheatState* TrainerWindow::cheatState(size_t i) const { return i < status_.cheats.size() ? &status_.cheats[i] : nullptr; }

const ValueState* TrainerWindow::valueState(const std::string& name) const
{
    const auto it = valueIndex_.find(name);
    if (it == valueIndex_.end() || it->second >= values_.size()) return nullptr;
    return &values_[it->second];
}

const RowModel* TrainerWindow::rowByIndex(int cheatIndex) const
{
    if (!engine_ || cheatIndex < 0) return nullptr;
    const auto& cheats = engine_->file().cheats;
    if (static_cast<size_t>(cheatIndex) >= cheats.size()) return nullptr;
    return menu_.findRow(cheats[static_cast<size_t>(cheatIndex)].id);
}

void TrainerWindow::setRowError(size_t cheatIndex, const std::string& msg, double seconds)
{
    if (cheatIndex >= rows_.size()) return;
    rows_[cheatIndex].error = msg;
    rows_[cheatIndex].errorUntil = ImGui::GetTime() + seconds;
}

std::string TrainerWindow::liveText(const RowModel& row, const CheatState* cs, bool* ok) const
{
    *ok = false;
    if (cs && cs->armed && cs->armable) {
        *ok = true;
        return "Ready";
    }
    // A switch with no value behind it says "Active" while it is on and nothing otherwise: the
    // switch itself already shows off.
    if (row.action == Action::Patch) {
        if (!cs || !cs->available) return {};
        *ok = true;
        return cs->on ? "Active" : "";
    }
    if (row.valueName.empty()) return {};
    const ValueState* vs = valueState(row.valueName);
    // A value the game has not used yet (no save is open): it is on its way, not broken.
    if (vs && !vs->ok && vs->waiting) return "Waiting";
    if (!vs || !vs->ok) return "--";
    *ok = true;
    // The switches, buttons and lists of a trainer that works inside the game are requests to it, not
    // something the game shows: their numbers say nothing to the player.
    const bool inGame = engine_ && !engine_->file().trainer.plugin.empty();
    if (inGame && row.control == Control::Toggle) return cs && cs->on ? "Active" : "";
    if (inGame && (row.control == Control::Button || row.control == Control::Select)) return {};
    if (row.control == Control::Select) {
        const double v = vs->value.toDouble();
        for (size_t i = 0; i < row.optionValues.size(); ++i)
            if (row.optionValues[i] == v) return row.optionNames[i];
    }
    return formatLiveValue(vs->type, vs->value);
}

// ============================================================================ commands
void TrainerWindow::request(const RowModel& row, PendingKind kind, int option, double number, const std::string& text)
{
    Pending p;
    p.kind = kind;
    p.row = static_cast<int>(row.cheatIndex);
    p.option = option;
    p.number = number;
    p.text = text;
    const CheatState* cs = cheatState(row.cheatIndex);
    const bool turningOff = kind == PendingKind::Toggle && cs && isOn(*cs);
    const auto acc = settings_.warningsAccepted.find(row.id);
    const bool accepted = acc != settings_.warningsAccepted.end() && acc->second;
    if (!row.warning.empty() && !turningOff && !accepted) {
        pending_ = p;
        openWarning_ = true;
        return;
    }
    execute(p);
}

void TrainerWindow::execute(const Pending& p)
{
    const RowModel* row = rowByIndex(p.row);
    if (!row || !engine_) return;
    const CheatState* cs = cheatState(row->cheatIndex);
    const bool later = cs && cs->armable;   // it cannot run yet: set it up, and the engine does it when it can
    CommandResult r{true, {}};
    switch (p.kind) {
    case PendingKind::None: return;
    case PendingKind::Toggle: r = later ? engine_->arm(row->id, !cs->armed) : engine_->toggle(row->id, !(cs && cs->on)); break;
    case PendingKind::Press: r = engine_->press(row->id); break;
    case PendingKind::Select: r = later ? engine_->armSelect(row->id, p.option) : engine_->select(row->id, p.option); break;
    case PendingKind::Number:
        if (!p.text.empty()) {
            applyNumberText(*row, p.text);
            return;
        }
        r = later ? engine_->armNumber(row->id, p.number) : engine_->setNumber(row->id, p.number);
        break;
    }
    if (!r.ok) setRowError(row->cheatIndex, capitalized(r.message));
    else if (row->cheatIndex < rows_.size()) rows_[row->cheatIndex].error.clear();
    muteSound();
    poll(true);
}

void TrainerWindow::applyNumberText(const RowModel& row, const std::string& text)
{
    RowUi& ui = rows_[row.cheatIndex];
    double dv = 0;
    int64_t iv = 0;
    const bool isInt = row.integer && parseIntegerText(text, iv);
    if (!isInt && !parseNumberText(text, dv)) {
        setRowError(row.cheatIndex, "\"" + text + "\" is not a number");
        return;
    }
    const double check = isInt ? static_cast<double>(iv) : dv;
    if (row.integer && !isInt && check != std::floor(check)) {
        setRowError(row.cheatIndex, "Enter a whole number");
        return;
    }
    if (check < row.min || check > row.max) {
        setRowError(row.cheatIndex, "Enter a value from " + formatControlValue(row, row.min) + " to " + formatControlValue(row, row.max));
        return;
    }
    const CheatState* cs = cheatState(row.cheatIndex);
    const CommandResult r = cs && cs->armable ? engine_->armNumber(row.id, check) : isInt ? engine_->setNumber(row.id, iv) : engine_->setNumber(row.id, dv);
    muteSound();
    if (!r.ok) {
        setRowError(row.cheatIndex, capitalized(r.message));
    } else {
        ui.error.clear();
        const std::string shown = isInt ? formatInteger(iv) : formatNumber(dv, row.decimals);
        std::snprintf(ui.input, sizeof(ui.input), "%s", shown.c_str());
        ui.inputInit = true;
    }
    poll(true);
}

std::string TrainerWindow::harnessToggle(const std::string& id)
{
    if (!engine_) return "no file";
    const CheatState* cs = nullptr;
    for (const CheatState& c : status_.cheats)
        if (c.id == id) cs = &c;
    const CommandResult r = cs && cs->armable ? engine_->arm(id, !cs->armed) : engine_->toggle(id, !(cs && cs->on));
    muteSound();
    poll(true);
    return r.ok ? std::string() : r.message;
}

std::string TrainerWindow::harnessPress(const std::string& id)
{
    if (!engine_) return "no file";
    const CommandResult r = engine_->press(id);
    muteSound();
    poll(true);
    return r.ok ? std::string() : r.message;
}

std::string TrainerWindow::harnessSet(const std::string& id, const std::string& number)
{
    const RowModel* row = menu_.findRow(id);
    if (!row) return "no cheat " + id;
    applyNumberText(*row, number);
    return rows_[row->cheatIndex].error;
}

// ============================================================================ hotkey editor
void TrainerWindow::beginCapture(int cheatIndex)
{
    captureIndex_ = cheatIndex;
    captureMessage_.clear();
    captureArmed_ = false;
}

void TrainerWindow::harnessCapture(const std::string& id)
{
    if (const RowModel* row = menu_.findRow(id)) beginCapture(static_cast<int>(row->cheatIndex));
}

void TrainerWindow::cancelCapture()
{
    captureIndex_ = -1;
    captureMessage_.clear();
}

void TrainerWindow::captureKeyEvent(uint32_t vk, bool ctrl, bool shift, bool alt)
{
    if (captureIndex_ < 0) return;
    const CaptureResult r = captureKey(vk, ctrl, shift, alt);
    switch (r.kind) {
    case CaptureResult::Kind::Ignore: break;
    case CaptureResult::Kind::Cancel: cancelCapture(); break;
    case CaptureResult::Kind::Clear: applyHotkey(captureIndex_, ""); break;
    case CaptureResult::Kind::Set: applyHotkey(captureIndex_, r.text); break;
    case CaptureResult::Kind::Unsupported: captureMessage_ = r.text; break;
    }
}

void TrainerWindow::applyHotkey(int rowIndex, const std::string& text)
{
    const int idx = rowIndex;
    captureIndex_ = -1;
    captureMessage_.clear();
    if (!engine_ || idx < 0 || static_cast<size_t>(idx) >= engine_->file().cheats.size()) return;
    const Cheat& c = engine_->file().cheats[static_cast<size_t>(idx)];
    const CommandResult r = engine_->setHotkey(c.id, text);
    muteSound();
    if (!r.ok) {
        setRowError(static_cast<size_t>(idx), capitalized(r.message));
    } else {
        rows_[static_cast<size_t>(idx)].error.clear();
        settings_.setHotkey(c.id, text, c.hotkey);
        saveSettings();
    }
    poll(true);
}

// ============================================================================ frame
void TrainerWindow::draw()
{
    now_ = ImGui::GetTime();
    poll(false);
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::Begin("##paradox", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar(3);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(w::GapSm(), 0.0f));

    const float W = vp->Size.x, H = vp->Size.y;
    // One panel floating on the backdrop (the library has two: its sidebar and this).
    const w::Shell sh = w::ShellFor(vp->Pos, vp->Size, false);
    const float titleH = sh.brandH, footerH = w::Px(32);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    w::ShellBackdrop(dl, vp->Pos, ImVec2(vp->Pos.x + W, vp->Pos.y + H), sh);
    w::ShellPanel(dl, sh.mainA, sh.mainB);
    const float pw = sh.mainB.x - sh.mainA.x, ph = sh.mainB.y - sh.mainA.y;
    drawTitleBar(sh, pw);

    const float padX = W >= w::Px(1000) ? w::Px(32) : w::Px(24);
    ImGui::SetCursorScreenPos(ImVec2(sh.mainA.x, sh.mainA.y + titleH));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padX, w::Px(24)));
    ImGui::BeginChild("##main", ImVec2(pw, std::max(1.0f, ph - titleH - footerH)), ImGuiChildFlags_AlwaysUseWindowPadding, 0);
    ImGui::PopStyleVar();
    drawBody(ImGui::GetContentRegionAvail().x);
    w::EndScrollChild();

    ImGui::SetCursorScreenPos(ImVec2(sh.mainA.x, sh.mainB.y - footerH));
    drawFooter(pw, footerH);
    drawOverlays();
    w::ShellCorners("##corners", sh.mainA, sh.mainB);
    ImGui::PopStyleVar();
    ImGui::End();
}

void TrainerWindow::drawEmbedded(float width, float height)
{
    now_ = ImGui::GetTime();
    poll(false);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(w::GapSm(), 0.0f));
    const float padX = width >= w::Px(900) ? w::Px(32) : w::Px(24);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padX, w::Px(24)));
    ImGui::BeginChild("##gamepage", ImVec2(width, std::max(1.0f, height)), ImGuiChildFlags_AlwaysUseWindowPadding, 0);
    ImGui::PopStyleVar();
    if (chrome_.drawBackdrop && engine_) {
        ImGuiWindow* win = ImGui::GetCurrentWindow();
        win->DrawList->PushClipRect(win->Pos, ImVec2(win->Pos.x + win->Size.x, win->Pos.y + win->Size.y), false);
        chrome_.drawBackdrop(win->DrawList, win->Pos, ImVec2(win->Pos.x + win->Size.x, win->Pos.y + win->Size.y));
        win->DrawList->PopClipRect();
    }
    contentRight_ = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    drawBody(ImGui::GetContentRegionAvail().x);
    w::EndScrollChild();
    drawOverlays();
    ImGui::PopStyleVar();
}

const CheatFile* TrainerWindow::cheatFile() const { return engine_ ? &engine_->file() : nullptr; }

void TrainerWindow::attachNow()
{
    if (!engine_) return;
    engine_->attach();
    poll(true);
}

// ============================================================================ hotkey sounds
bool TrainerWindow::soundsActive() const { return engine_ && opt_.playTone && opt_.hotkeys && hotkeySounds_; }

bool TrainerWindow::wantsSoundTick() const { return soundsActive() && soundBaseValid_ && soundBase_.state == EngineState::Attached; }

void TrainerWindow::soundTick()
{
    if (!soundsActive()) {
        soundBaseValid_ = false;
        return;
    }
    // Often enough that the tone follows the key at once while attached; rarely otherwise.
    const auto now = std::chrono::steady_clock::now();
    const auto every = std::chrono::milliseconds(wantsSoundTick() ? 30 : 250);
    if (soundBaseValid_ && now - lastSoundTick_ < every) return;
    lastSoundTick_ = now;
    EngineStatus s = engine_->status();
    if (soundBaseValid_)
        if (const Tone t = hotkeyTone(soundBase_, s); t != Tone::None) opt_.playTone(t);
    soundBase_ = std::move(s);
    soundBaseValid_ = true;
}

void TrainerWindow::muteSound()
{
    if (engine_ && soundBaseValid_) soundBase_ = engine_->status();
}

std::string TrainerWindow::takeHeroAction()
{
    std::string a;
    a.swap(heroAction_);
    return a;
}

void TrainerWindow::drawBody(float cw)
{
    if (!engine_) {
        drawEmpty(cw);
        return;
    }
    drawHero(cw);
    drawBanner(cw);
    if (chrome_.drawAfterBanner) chrome_.drawAfterBanner(cw);
    if (status_.state == EngineState::BadFile) drawProblems(cw);
    else drawMenu(cw);
}

void TrainerWindow::drawOverlays()
{
    drawSignaturesPopup();
    drawPresetsPopup();
    drawWarningDialog();
    // A click anywhere but the chip being edited ends the capture.
    if (captureIndex_ >= 0) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) captureArmed_ = true;
        else if (captureArmed_ && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) cancelCapture();
    }
}

// ---------------------------------------------------------------- title strip
void TrainerWindow::drawTitleBar(const w::Shell& sh, float width)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 o = sh.mainA;
    const float h = sh.brandH;
    w::GlassBar(dl, o, ImVec2(o.x + width, o.y + h));
    w::BrandMarkAt(dl, sh.markPos, sh.markSize);
    ImFont* bf = th::F().brand;
    dl->AddText(bf, w::FontPx(bf), sh.namePos, w::Col(th::Text()), "Paradox");

    if (engine_) {
        const char* label = "Open cheat file";
        const float btnW = w::ButtonW(label);
        ImGui::SetCursorScreenPos(ImVec2(o.x + width - w::Px(16) - btnW, o.y + std::round((h - w::ControlH()) * 0.5f)));
        if (w::Button(label, w::ButtonKind::Ghost)) openRequested_ = true;
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) w::Tooltip("Open another game's trainer.json. The current game is detached first.");
    }
}

// ---------------------------------------------------------------- empty state
void TrainerWindow::drawEmpty(float width)
{
    const float availH = ImGui::GetContentRegionAvail().y;
    const float blockH = w::Px(48 + 16 + 24 + 6 + 60 + 24 + 32);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + std::max(0.0f, std::round((availH - blockH) * 0.4f)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(w::GapSm(), w::Px(4)));
    w::EmptyState("No cheat file open",
                  "Open a game's trainer.json to build its cheat menu. You can also drop the file on this window "
                  "or start Paradox with the file as its argument.");
    ImGui::PopStyleVar();
    ImGui::Dummy(ImVec2(0, w::Px(24)));
    const char* label = "Open cheat file";
    const float bw = w::ButtonW(label);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::round((width - bw) * 0.5f));
    if (w::Button(label, w::ButtonKind::Primary)) openRequested_ = true;
}

// ---------------------------------------------------------------- game header
// Cover tile | big title                                | Remember cheats  Presets  Detach  Play
//            | status tiles: equal cells as tall as the buttons, ending on the same right edge
// No process name, version or date here: the page is for people who want the cheats. Those
// facts are in the "About this trainer" card.
namespace {
// Icon buttons for the chrome's secondary actions; the rest are text buttons.
bool HeroIconFor(const HeroChrome::Action& a, w::Icon* icon)
{
    if (a.id == "help") *icon = w::Icon::Help;
    else if (a.id == "remove") *icon = w::Icon::Close;
    else if (a.id == "favourite") *icon = a.active ? w::Icon::StarFilled : w::Icon::Star;
    else return false;
    return true;
}
}  // namespace

void TrainerWindow::drawHero(float width)
{
    const CheatFile& cf = engine_->file();
    const EngineStatus& st = status_;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 o = ImGui::GetCursorScreenPos();
    const ImVec2 start = ImGui::GetCursorPos();

    const float titleH = w::Px(40), pillH = w::Px(40), bigH = w::Px(40);
    const float blockH = titleH + w::Px(16) + pillH;
    const bool hasCover = static_cast<bool>(chrome_.drawCover);
    // A cover is portrait (2:3), so the tile is too and the whole cover shows.
    const float coverS = hasCover ? blockH : 0.0f;
    const float coverW = std::round(coverS * 2.0f / 3.0f);
    const float textX = o.x + (hasCover ? coverW + w::Px(20) : 0.0f);
    const float right = o.x + width;
    if (hasCover) {
        const ImVec2 ca = o, cb(o.x + coverW, o.y + coverS);
        w::RaisedShadow(dl, ca, cb, w::RadiusCard(), 1.0f);
        chrome_.drawCover(dl, ca, cb);
        dl->AddRect(ca, cb, w::Col(w::Alpha(ImVec4(1, 1, 1, 1), 0.10f)), w::RadiusCard());
    }

    // Right block on the title row: Remember cheats, Attach / Detach, the primary actions (Play).
    struct RightItem {
        int kind;   // 0 remember, 1 attach, 2 chrome action, 3 presets
        size_t action;
        float w;
    };
    std::vector<RightItem> rightItems;
    const bool canRemember = !settingsFile_.empty() && st.state != EngineState::BadFile;
    const char* rememberLabel = "Remember cheats";
    if (canRemember) rightItems.push_back({0, 0, std::round(w::Px(16) + w::TextW(th::F().bodyBold, rememberLabel) + w::Px(12) + w::ToggleW() + w::Px(10))});
    if (canRemember) rightItems.push_back({3, 0, std::max(w::ButtonIconW("Presets"), w::OnOffW())});
    const bool detached = st.state == EngineState::Detached;
    const bool canToggleAttach = st.state != EngineState::BadFile && st.state != EngineState::Stopped;
    const char* attachLabel = detached ? "Attach" : "Detach";
    if (canToggleAttach) rightItems.push_back({1, 0, std::max(w::ButtonW(attachLabel), w::OnOffW())});
    std::vector<size_t> iconActions;
    for (size_t i = 0; i < chrome_.actions.size(); ++i) {
        const HeroChrome::Action& a = chrome_.actions[i];
        w::Icon ic;
        if (!a.primary && HeroIconFor(a, &ic)) {
            iconActions.push_back(i);
            continue;
        }
        const float aw = std::max(a.playIcon ? w::ButtonIconW(a.label.c_str()) : w::ButtonW(a.label.c_str()), w::OnOffW());
        rightItems.push_back({2, i, aw});
    }
    float rightW = 0.0f;
    for (const RightItem& r : rightItems) rightW += (rightW > 0 ? w::GapSm() : 0.0f) + r.w;

    // Title with its icon buttons after it.
    ImFont* tf = th::F().hero ? th::F().hero : th::F().title;
    const std::string title = cf.game.name.empty() ? u8(file_.filename()) : cf.game.name;
    const float iconD = w::Px(36);
    const float iconsW = iconActions.empty() ? 0.0f : w::Px(12) + iconActions.size() * iconD + (iconActions.size() - 1) * w::GapSm();
    float titleRowW = right - textX;
    bool stacked = false;   // narrow: the right block moves below the pills
    if (rightW > 0.0f && titleRowW - rightW - w::Px(24) < std::max(w::Px(220), iconsW + w::Px(120))) stacked = true;
    if (!stacked && rightW > 0.0f) titleRowW -= rightW + w::Px(24);
    const float titleMax = std::max(w::Px(80), titleRowW - iconsW);
    const float tpx = w::FontPx(tf);
    const float top = o.y;
    bool clipped = w::DrawTextFit(dl, tf, ImVec2(textX, std::floor(top + (titleH - tpx) * 0.5f)), th::Text(), title.c_str(), titleMax);
    if (clipped && ImGui::IsMouseHoveringRect(ImVec2(textX, top), ImVec2(textX + titleMax, top + titleH))) w::Tooltip(title.c_str());
    float ix = textX + std::min(w::TextW(tf, title.c_str()), titleMax) + w::Px(12);
    for (size_t i : iconActions) {
        const HeroChrome::Action& a = chrome_.actions[i];
        w::Icon ic = w::Icon::Help;
        HeroIconFor(a, &ic);
        ImGui::SetCursorScreenPos(ImVec2(ix, std::round(top + (titleH - iconD) * 0.5f)));
        ImGui::BeginDisabled(!a.enabled);
        if (w::IconButton(("##hero_" + a.id).c_str(), ic, a.tip.empty() ? a.label.c_str() : (a.label + ". " + a.tip).c_str(), iconD, a.active)) heroAction_ = a.id;
        ImGui::EndDisabled();
        ix += iconD + w::GapSm();
    }

    // Status tiles (the status bar of the game page): equal cells across the text column.
    using Pill = w::StatusTile;
    std::vector<Pill> pills;
    {
        Pill p;
        p.id = "game";
        p.label = "Game";
        switch (st.state) {
        case EngineState::Attached:
            p.dot = th::Good();
            p.value = "Attached";
            p.tip = st.message;
            break;
        case EngineState::Waiting:
            p.dot = th::TextDim();
            p.value = opt_.pid ? "Waiting for pid " + std::to_string(opt_.pid) : chrome_.plain ? std::string("Not running") : "Waiting for " + cf.game.process;
            p.tip = st.message + ". Paradox attaches as soon as the game runs.";
            break;
        case EngineState::Refused:
            p.dot = th::Bad();
            p.value = st.pid ? "Refused, pid " + std::to_string(st.pid) : "Refused";
            p.tip = st.message;
            break;
        case EngineState::Detached:
            p.dot = th::TextDim();
            p.value = "Detached";
            p.tip = "Paradox is not attached. Click Attach to use the cheats again.";
            break;
        case EngineState::BadFile:
            p.dot = th::Bad();
            p.value = "Cheat file has errors";
            p.tip = st.message;
            break;
        case EngineState::Stopped:
            p.dot = th::TextDim();
            p.value = "Stopped";
            break;
        }
        pills.push_back(p);
    }
    if (st.state != EngineState::BadFile) {
        // One plain answer to "will the cheats work?". It stands for two checks: the game build
        // against the builds the trainer was verified on, and the signatures found in the game.
        // The detail is in the tooltip and, on click, in the signatures list.
        Pill p;
        p.id = "cheats";
        p.label = "Cheats";
        const bool attached = st.state == EngineState::Attached;
        const bool hasSigs = attached && st.signaturesTotal > 0;
        if (!attached) {
            p.dot = th::TextDim();
            p.value = st.state == EngineState::Waiting ? "Checked when the game runs" : "Not checked";
            p.tip = "Paradox checks the trainer against your game version when it attaches.";
        } else if (hasSigs && st.signaturesOk == 0) {
            p.dot = th::Bad();
            p.value = "Not available";
            p.tip = "This trainer does not match your game version, so its cheats cannot be used.";
        } else if (hasSigs && st.signaturesOk < st.signaturesTotal) {
            p.dot = th::Warn();
            p.value = "Some unavailable";
            p.tip = "Part of this trainer does not match your game version. The cheats that do match work; the others are greyed out.";
        } else if (!engine_->file().trainer.plugin.empty() && !st.cheats.empty() && !st.cheats[0].available && !st.cheats[0].waiting) {
            p.dot = th::Bad();
            p.value = "Not available";
            p.tip = st.cheats[0].reason;
        } else if (st.build == BuildCheck::NotVerified) {
            p.dot = hasSigs ? th::Good() : th::Warn();
            p.value = hasSigs ? "Ready" : "Untested game version";
            p.tip = hasSigs ? "Every cheat matches your game. This game version is newer or older than the ones the trainer was tested on."
                            : "This game version is not one the trainer was tested on.";
        } else {
            p.dot = th::Good();
            p.value = "Ready";
            p.tip = "The trainer matches your game version.";
        }
        if (attached) {
            // The technical lines, for whoever wants them.
            p.tip += "\n";
            p.tip += st.build == BuildCheck::Verified ? "\nGame build: " + (st.buildLabel.empty() ? std::string("verified") : st.buildLabel + ", verified")
                     : st.build == BuildCheck::NotVerified ? std::string("\nGame build: not in the verified list") : std::string();
            if (st.peTimestamp) {
                char buf[96];
                std::snprintf(buf, sizeof(buf), " (0x%08X, image size 0x%X)", st.peTimestamp, st.sizeOfImage);
                if (st.build != BuildCheck::Unknown) p.tip += buf;
            }
            if (hasSigs) {
                p.tip += "\nSignatures: " + std::to_string(st.signaturesOk) + " of " + std::to_string(st.signaturesTotal) + " found";
                int shown = 0;
                for (const SignatureState& sg : st.signatures) {
                    if (sg.ok) continue;
                    if (shown++ < 8) p.tip += "\n  " + sg.name + ": " + sg.status + (sg.error.empty() ? "" : " (" + sg.error + ")");
                }
                if (shown > 8) p.tip += "\n  ... and " + std::to_string(shown - 8) + " more";
                p.tip += "\nClick for the full list.";
                p.clickable = true;
            }
        }
        pills.push_back(p);
    }
    if (st.state != EngineState::BadFile) {
        Pill p;
        p.id = "multiplayer";
        p.label = "Multiplayer";
        if (st.cheatsBlocked) {
            p.dot = th::Bad();
            p.value = "Online, cheats off";
            p.tip = "An online session was detected; this trainer is blocked online, so every cheat is off.";
        } else {
            p.dot = th::Info();
            p.value = multiplayerLabel(st.multiplayer);
            switch (st.multiplayer) {
            case Multiplayer::Blocked: p.tip = "This trainer is for single player. Turn every cheat off before you play online."; break;
            case Multiplayer::Local: p.tip = "Works alone and in co-op. Friends do not need Paradox. Ask them first."; break;
            case Multiplayer::Plugin: p.tip = "The game plugin keeps every player in sync."; break;
            }
        }
        pills.push_back(p);
    }

    const float y0 = top + titleH + w::Px(16);
    int tileClicked = -1;
    const float tilesH = w::StatusTiles(ImVec2(textX, y0), right - textX, pills, &tileClicked);
    if (tileClicked >= 0) showSignaturesPopup_ = true;
    float bottom = std::max(y0 + tilesH, o.y + coverS);

    // The right block: on the title row, or (narrow) on its own row under everything.
    if (!rightItems.empty()) {
        float ry = std::round(top + (titleH - bigH) * 0.5f);
        if (stacked) {
            ry = bottom + w::Px(16);
            bottom = ry + bigH;
        }
        float bx = right - rightW;
        if (stacked) bx = std::max(o.x, bx);
        for (const RightItem& r : rightItems) {
            ImGui::SetCursorScreenPos(ImVec2(bx, ry));
            if (r.kind == 0) {
                // A capsule the size of the buttons: label and switch.
                ImGui::PushID("##remember");
                const ImVec2 a(bx, ry), b(bx + r.w, ry + bigH);
                const bool on = settings_.rememberCheats;
                ImGui::InvisibleButton("##hit", ImVec2(r.w, bigH));
                const bool hov = ImGui::IsItemHovered();
                const bool click = ImGui::IsItemClicked();
                dl->AddRectFilled(a, b, w::Col(w::Alpha(th::Surface(), hov ? 0.86f : 0.72f)), w::Radius());
                dl->AddRect(a, b, w::Col(w::Alpha(ImVec4(1, 1, 1, 1), hov ? 0.14f : 0.08f)), w::Radius());
                const float lx = bx + w::Px(16);
                ImFont* lf = th::F().bodyBold;
                const float lpx = w::FontPx(lf);
                dl->AddText(lf, lpx, ImVec2(lx, std::floor(ry + (bigH - lpx) * 0.5f)), w::Col(th::Text()), rememberLabel);
                ImGui::SetCursorScreenPos(ImVec2(b.x - w::Px(10) - w::ToggleW(), std::round(ry + (bigH - w::ControlH()) * 0.5f)));
                const bool flip = w::Toggle("##sw", on);
                if (click || flip) setRememberCheats(!on);
                if (hov || ImGui::IsItemHovered()) {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    w::Tooltip(on ? "On: the switches you turn on come back on every time you play this game. Click to stop remembering."
                                  : "Turn on to have the switches you use come back on the next time Paradox attaches to this game.");
                }
                ImGui::PopID();
            } else if (r.kind == 3) {
                if (w::ButtonIcon("##presets", w::Icon::Bookmark, "Presets", w::ButtonKind::Secondary, ImVec2(r.w, bigH))) showPresetsPopup_ = true;
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
                    w::Tooltip(settings_.presets.empty() ? "Save the switches that are on as a named preset, and bring them back with one click."
                                                         : (std::to_string(settings_.presets.size()) + (settings_.presets.size() == 1 ? " saved preset." : " saved presets.")).c_str());
            } else if (r.kind == 1) {
                if (w::Button((std::string(attachLabel) + "##attach").c_str(), detached ? w::ButtonKind::Primary : w::ButtonKind::Secondary, ImVec2(r.w, bigH))) {
                    if (detached) engine_->attach();
                    else engine_->detach();
                    poll(true);
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
                    w::Tooltip(detached ? "Attach to the game again." : "Turn every cheat off, restore the game's code and stop attaching.");
            } else {
                const HeroChrome::Action& a = chrome_.actions[r.action];
                ImGui::BeginDisabled(!a.enabled);
                const w::ButtonKind kind = a.primary ? w::ButtonKind::Primary : w::ButtonKind::Secondary;
                const std::string id = "##hero_" + a.id;
                const bool pressed = a.playIcon ? w::ButtonIcon(id.c_str(), w::Icon::Play, a.label.c_str(), kind, ImVec2(r.w, bigH))
                                                : w::Button((a.label + id).c_str(), kind, ImVec2(r.w, bigH));
                ImGui::EndDisabled();
                if (pressed) heroAction_ = a.id;
                if (!a.tip.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_AllowWhenDisabled)) w::Tooltip(a.tip.c_str());
            }
            bx += r.w + w::GapSm();
        }
    }

    ImGui::SetCursorPos(start);
    ImGui::Dummy(ImVec2(width, bottom - o.y + w::Px(28)));
}

// ---------------------------------------------------------------- banner under the header
void TrainerWindow::drawBanner(float width)
{
    const EngineStatus& st = status_;
    const CheatFile& cf = engine_->file();
    ImVec4 dot = th::TextDim();
    std::string text, detail;
    switch (st.state) {
    case EngineState::Waiting:
        dot = th::Warn();
        text = opt_.pid ? "Waiting for process " + std::to_string(opt_.pid) + " (" + cf.game.process + ")."
               : !chrome_.waitingHint.empty()
                   ? chrome_.waitingHint
                   : "Start " + (cf.game.name.empty() ? cf.game.process : cf.game.name) + ". Paradox attaches as soon as " +
                         cf.game.process + " is running.";
        if (st.message.find(": ") != std::string::npos) detail = st.message;
        if (const auto n = std::count_if(st.cheats.begin(), st.cheats.end(), [](const CheatState& c) { return c.armed; }); n > 0)
            text += " " + std::to_string(n) + (n == 1 ? " cheat is" : " cheats are") + " set up and will start with it.";
        else text += " Set your cheats up now if you like; they start with the game.";
        break;
    case EngineState::Refused:
        dot = th::Bad();
        text = st.antiCheat.empty() ? "Paradox will not attach to this process." : "Paradox will not attach: this game runs anti-cheat.";
        detail = st.message;
        break;
    case EngineState::Detached:
        text = "Detached. Every cheat is off and the game's code is restored. Click Attach to use the cheats again.";
        break;
    case EngineState::BadFile:
        dot = th::Bad();
        text = "This cheat file has errors, so no cheats can run. Fix them (paradox-re cheats check) and open it again.";
        break;
    case EngineState::Attached:
        if (!restoreNote_.empty() && now_ < restoreNoteUntil_ && !st.cheatsBlocked && st.signaturesOk >= st.signaturesTotal) {
            dot = th::Good();
            text = restoreNote_;
        } else if (st.cheatsBlocked) {
            dot = th::Bad();
            text = "An online session is running: every cheat is off while the game is online.";
        } else if (st.signaturesOk < st.signaturesTotal) {
            dot = th::Warn();
            const int failed = st.signaturesTotal - st.signaturesOk;
            text = std::to_string(failed) + (failed == 1 ? " signature was" : " signatures were") +
                   " not found in this game version, so some cheats are unavailable. Hover a greyed-out cheat to see why.";
        }
        break;
    case EngineState::Stopped: text = "The engine is stopped."; break;
    }
    // The warning every cheat of this trainer carries, said once here instead of on every row.
    if (!menu_.commonWarning.empty() && st.state != EngineState::BadFile) {
        if (text.empty()) {
            dot = th::Warn();
            text = menu_.commonWarning;
        } else {
            detail += (detail.empty() ? "" : "\n") + menu_.commonWarning;
        }
    }
    if (!settingsError_.empty()) {
        if (text.empty()) {
            dot = th::Warn();
            text = settingsError_;
        } else {
            detail += (detail.empty() ? "" : "\n") + settingsError_;
        }
    }
    if (text.empty()) return;

    ImFont* bf = th::F().body;
    ImFont* sf = th::F().smallText;
    const float padX = w::Pad(), padY = w::Px(14);
    const float textX = padX + w::Px(8) + w::Px(12);
    const float tw = width - textX - padX;
    const float h1 = WrappedH(bf, text, tw);
    const float h2 = detail.empty() ? 0.0f : w::Px(4) + WrappedH(sf, detail, tw);
    const float h = std::max(w::Px(48), std::round(h1 + h2 + padY * 2.0f));
    const ImVec2 o = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    w::RaisedShadow(dl, o, ImVec2(o.x + width, o.y + h), w::RadiusCard(), 0.8f);
    w::GlassPanel(dl, o, ImVec2(o.x + width, o.y + h), w::RadiusCard(), 0.72f);
    const float ty = o.y + std::round((h - h1 - h2) * 0.5f);
    const float lineH = w::FontPx(bf);
    w::StatusDot(dl, ImVec2(o.x + padX + w::Px(4), ty + lineH * 0.5f + 1.0f), dot);
    DrawWrapped(dl, bf, ImVec2(o.x + textX, ty), th::Text(), text, tw);
    if (!detail.empty()) DrawWrapped(dl, sf, ImVec2(o.x + textX, ty + h1 + w::Px(4)), th::TextMuted(), detail, tw);
    ImGui::Dummy(ImVec2(width, h + w::Gap()));
}

// ---------------------------------------------------------------- problems of a bad cheat file
void TrainerWindow::drawProblems(float width)
{
    const EngineStatus& st = status_;
    size_t errors = 0, warnings = 0;
    for (const Problem& p : st.fileProblems) (p.isError() ? errors : warnings)++;
    const std::string hint = std::to_string(errors) + (errors == 1 ? " error" : " errors") +
                             (warnings ? ", " + std::to_string(warnings) + (warnings == 1 ? " warning" : " warnings") : "");
    if (w::BeginCard("##problems", ImVec2(width, 0))) {
        w::CardHeader("Cheat file problems", hint.c_str());
        ImFont* f = th::F().body;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float iw = ImGui::GetContentRegionAvail().x;
        const float textX = w::Px(20);
        size_t shown = 0;
        for (const Problem& p : st.fileProblems) {
            if (++shown > 40) break;
            const std::string text = (p.where.empty() ? "" : p.where + ": ") + p.message;
            const float h = std::max(w::Px(20), WrappedH(f, text, iw - textX));
            const ImVec2 o = ImGui::GetCursorScreenPos();
            w::StatusDot(dl, ImVec2(o.x + w::Px(4), o.y + w::Px(10)), p.isError() ? th::Bad() : th::Warn());
            DrawWrapped(dl, f, ImVec2(o.x + textX, o.y), th::Text(), text, iw - textX);
            ImGui::Dummy(ImVec2(iw, h + w::Px(8)));
        }
        const ImVec2 o = ImGui::GetCursorScreenPos();
        DrawWrapped(dl, th::F().smallText, o, th::TextMuted(), "File: " + shortFileLabel(file_), iw);
        ImGui::Dummy(ImVec2(iw, w::Px(18)));
    }
    w::EndCard();
    ImGui::Dummy(ImVec2(width, w::Gap()));
    drawSideCards(width);
}

// ---------------------------------------------------------------- the cheat menu and side column
void TrainerWindow::drawMenu(float width)
{
    const bool wide = width >= w::Px(940);
    const float sideW = wide ? w::Px(280) : width;
    const float leftW = wide ? width - sideW - w::Gap() : width;
    const float x0 = ImGui::GetCursorPosX();
    const float y0 = ImGui::GetCursorPosY();
    float y = y0;
    if (menu_.cards.empty()) {
        if (w::BeginCard("##nocheats", ImVec2(leftW, 0))) {
            w::CardHeader("No cheats", nullptr);
            ImGui::PushStyleColor(ImGuiCol_Text, th::TextMuted());
            ImGui::TextUnformatted("This cheat file has no cheats in any category.");
            ImGui::PopStyleColor();
        }
        w::EndCard();
        y = ImGui::GetCursorPosY() + w::Gap();
    }
    // The cheats the user pinned come first, in a card of their own; each is also still in its category.
    if (!pinnedCard_.rows.empty()) {
        ImGui::SetCursorPos(ImVec2(x0, y));
        drawCard(pinnedCard_, leftW);
        y = ImGui::GetCursorPosY() + w::Gap();
    }
    for (const CardModel& card : menu_.cards) {
        ImGui::SetCursorPos(ImVec2(x0, y));
        drawCard(card, leftW);
        y = ImGui::GetCursorPosY() + w::Gap();
    }
    // A pin clicked on a row: applied here, after both copies of the row are drawn.
    if (!pinFlip_.empty()) {
        const std::string id = std::move(pinFlip_);
        pinFlip_.clear();
        const bool pin = !settings_.isPinned(id);
        if (settings_.setPinned(id, pin)) {
            saveSettings();
            syncPinned();
        } else if (const RowModel* row = menu_.findRow(id); row && pin) {
            setRowError(row->cheatIndex, "The pinned card is full. Unpin a cheat first");
        }
    }
    float sideY = y;
    if (wide) sideY = y0;
    ImGui::SetCursorPos(ImVec2(wide ? x0 + leftW + w::Gap() : x0, sideY));
    drawSideCards(sideW);
    const float end = std::max(y - w::Gap(), ImGui::GetCursorPosY() - w::Gap());
    ImGui::SetCursorPos(ImVec2(x0, y0));
    ImGui::Dummy(ImVec2(width, end - y0));
}

namespace {
// The icon of a standard category (docs/platform/CHEAT_FILE.md lists them).
w::Icon CategoryIcon(const std::string& id)
{
    if (id == "player") return w::Icon::Person;
    if (id == "money") return w::Icon::Coins;
    if (id == "items") return w::Icon::Box;
    if (id == "units") return w::Icon::Truck;
    if (id == "world") return w::Icon::Globe;
    if (id == "game") return w::Icon::Sliders;
    return w::Icon::Grid;
}
}  // namespace

void TrainerWindow::drawCard(const CardModel& card, float width)
{
    const bool folded = collapsed_.count(card.id) > 0;
    const bool pinnedCard = card.id == kPinnedCardId;
    if (w::BeginCard(card.id.c_str(), ImVec2(width, 0))) {
        // Header: name, how many cheats (and how many are on), fold chevron. The whole row folds.
        const float iw = ImGui::GetContentRegionAvail().x;
        const ImVec2 o = ImGui::GetCursorScreenPos();
        const float hh = w::Px(24);
        ImGui::InvisibleButton("##fold", ImVec2(iw, hh));
        const bool hov = ImGui::IsItemHovered();
        if (ImGui::IsItemClicked()) {
            if (folded) collapsed_.erase(card.id);
            else collapsed_.insert(card.id);
        }
        if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImFont* hf = th::F().heading;
        ImFont* sf = th::F().smallText;
        const float hpx = w::FontPx(hf), spx = SmallPx();
        const float ty = std::floor(o.y + (hh - hpx) * 0.5f);
        // The category's own icon in a small tile; every trainer has the same categories.
        const float tile = hh, nameX = o.x + tile + w::Px(12);
        dl->AddRectFilled(o, ImVec2(o.x + tile, o.y + tile), w::Col(w::Alpha(th::Accent(), 0.12f)), w::RadiusSm());
        w::DrawIcon(dl, pinnedCard ? w::Icon::Pin : CategoryIcon(card.id), ImVec2(o.x + tile * 0.5f, o.y + tile * 0.5f), w::Col(th::Sky()), w::Px(16));
        dl->AddText(hf, hpx, ImVec2(nameX, ty), w::Col(th::Text()), card.name.c_str());
        int on = 0;
        for (const RowModel& r : card.rows)
            if (const CheatState* cs = cheatState(r.cheatIndex); cs && isOn(*cs) && r.control == Control::Toggle) ++on;
        const std::string count = std::to_string(card.rows.size()) + (card.rows.size() == 1 ? " cheat" : " cheats");
        float hx = nameX + w::TextW(hf, card.name.c_str()) + w::Px(12);
        const float sy = std::floor(o.y + (hh - spx) * 0.5f) + w::Px(1);
        dl->AddText(sf, spx, ImVec2(hx, sy), w::Col(th::TextMuted()), count.c_str());
        hx += w::TextW(sf, count.c_str());
        if (on > 0) {
            const std::string onText = std::to_string(on) + " on";
            hx += w::Px(12);
            w::StatusDot(dl, ImVec2(hx + w::Px(3), o.y + hh * 0.5f + w::Px(1)), th::Accent(), 3.0f);
            dl->AddText(sf, spx, ImVec2(hx + w::Px(12), sy), w::Col(th::Accent()), onText.c_str());
        }
        w::DrawIcon(dl, folded ? w::Icon::ChevronDown : w::Icon::ChevronUp, ImVec2(o.x + iw - w::Px(10), o.y + hh * 0.5f),
                    w::Col(hov ? th::Text() : th::TextMuted()));
        // What the figures beside each control are: a label over that column (the rows put it
        // one key cap and one gap in from the right edge).
        if (!folded) {
            const char* colLabel = "In game";
            const float lx = o.x + iw - w::Px(96) - w::Px(12) - w::TextW(sf, colLabel);
            if (lx > hx + w::Px(48)) dl->AddText(sf, spx, ImVec2(std::round(lx), sy), w::Col(th::TextDim()), colLabel);
        }
        if (hov) w::Tooltip(pinnedCard ? (folded ? "Show your pinned cheats." : "Fold your pinned cheats. Each one is also in its category below.")
                                       : (folded ? "Show this category's cheats." : "Fold this category."));
        if (!folded) {
            ImGui::Dummy(ImVec2(iw, w::Px(8)));
            bool first = true;
            for (const RowModel& row : card.rows) {
                drawRow(row, iw, first);
                first = false;
            }
        }
    }
    w::EndCard();
}

void TrainerWindow::drawRow(const RowModel& row, float iw, bool first)
{
    const CheatState* cs = cheatState(row.cheatIndex);
    RowUi& ui = rows_[row.cheatIndex];
    // Usable: it runs now, or it can be set up to run when the game is ready for it.
    const bool available = cs && (cs->available || cs->armable);
    const bool armed = cs && cs->armed && cs->armable;
    const bool capturingThis = captureIndex_ == static_cast<int>(row.cheatIndex);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 o = ImGui::GetCursorScreenPos();

    // Columns.
    const float gap = w::Px(12);
    const float keyW = w::Px(96);
    const float valW = w::Px(120);
    const float ctlW = std::clamp(std::round(iw * 0.34f / w::Px(4)) * w::Px(4), w::Px(232), w::Px(296));
    // Every action in the control column (the switch, Apply) is this wide and ends at the same x.
    const float actW = w::OnOffW();
    const float labelW = std::max(w::Px(80), iw - keyW - valW - ctlW - gap * 3.0f);
    const float xCtl = o.x + labelW + gap;
    const float xVal = xCtl + ctlW + gap;
    const float xKey = xVal + valW + gap;

    // Errors shown under the label: a failed command (for a few seconds), a write error the
    // engine keeps reporting (freeze), or the hotkey editor's prompt.
    if (!ui.error.empty() && ui.errorUntil > 0 && now_ > ui.errorUntil) ui.error.clear();
    std::string errorText = ui.error;
    if (errorText.empty() && cs && !cs->lastError.empty()) errorText = capitalized(cs->lastError);
    std::string promptText;
    if (capturingThis) promptText = captureMessage_.empty() ? "Press the new keys. Esc cancels, Backspace removes the hotkey." : captureMessage_;

    // Label block.
    ImFont* bf = th::F().body;
    ImFont* sf = th::F().smallText;
    // The description is behind the info mark after the name; what the cheat needs stays visible.
    std::string detail;
    if (!row.requiredNames.empty()) detail = std::string("Needs ") + joinNames(row.requiredNames) + " on.";
    const float nameH = w::Px(20);
    const float detailH = detail.empty() ? 0.0f : w::Px(2) + WrappedH(sf, detail, labelW);
    const float errH = errorText.empty() ? 0.0f : w::Px(2) + WrappedH(sf, errorText, labelW);
    const float promptH = promptText.empty() ? 0.0f : w::Px(2) + WrappedH(sf, promptText, labelW);
    const float labelH = nameH + detailH + errH + promptH;
    const float rowH = std::max(w::Px(56), std::round(std::max(w::ControlH(), labelH) + w::Px(20)));

    ImGui::PushID(row.id.c_str());
    ImGui::Dummy(ImVec2(iw, rowH));
    const ImVec2 rowMin = o, rowMax(o.x + iw, o.y + rowH);
    if (!first) w::FadeLine(dl, o.x, o.x + iw, o.y + 0.5f, w::Col(th::RowLine()));
    const bool isOn = (cs && cs->on && available) || armed;
    const bool hovRow = ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(rowMin, rowMax);
    // A row that is on: a faint accent wash and a bar on the card's left edge.
    {
        ImGuiWindow* win = ImGui::GetCurrentWindow();
        if (isOn || hovRow) {
            dl->PushClipRect(win->OuterRectClipped.Min, win->OuterRectClipped.Max, false);
            const float ex = win->Pos.x + 1.0f, ex2 = win->Pos.x + win->Size.x - 2.0f;
            dl->AddRectFilled(ImVec2(ex, o.y + 1.0f), ImVec2(ex2, o.y + rowH), w::Col(w::Alpha(isOn ? th::Accent() : ImVec4(1, 1, 1, 1), isOn ? 0.045f : 0.02f)));
            if (isOn) dl->AddRectFilled(ImVec2(ex, o.y + 1.0f), ImVec2(ex + w::Px(3), o.y + rowH), w::Col(th::Accent()));
            dl->PopClipRect();
        }
    }

    const float ly = o.y + std::round((rowH - labelH) * 0.5f);
    const float cy = o.y + std::round((rowH - w::ControlH()) * 0.5f);
    const ImVec4 nameColor = available ? th::Text() : w::Alpha(th::Text(), 0.5f);
    const ImVec4 mutedColor = available ? th::TextMuted() : w::Alpha(th::TextMuted(), 0.6f);

    // Name with badges (badges keep their size; the name is shortened if needed).
    float badgesW = 0.0f;
    std::vector<std::pair<const char*, ImVec4>> badges;
    if (!row.warning.empty() && row.warning != menu_.commonWarning) badges.push_back({"Caution", th::Warn()});
    if (row.plugin) badges.push_back({"Plugin", th::Info()});
    for (const auto& b : badges) badgesW += w::GapSm() + w::BadgeW(b.first);
    const float namePx = w::FontPx(bf);
    const bool hasInfo = !row.description.empty();
    const float infoW = hasInfo ? w::Px(8) + w::Px(16) : 0.0f;
    // The pin comes last on the name's line. Its room is always kept, so nothing moves when it
    // shows: under the pointer, or always once the cheat is pinned.
    const bool canPin = !settingsFile_.empty();
    const float pinBox = w::Px(24);
    const float pinW = canPin ? w::Px(4) + pinBox : 0.0f;
    // A switch or a button sits at the right end of the control column, so the name may run
    // into the part of that column they leave free.
    const bool smallControl = row.control == Control::Toggle || row.control == Control::Button;
    const float nameMaxW = std::max(w::Px(40), labelW + (smallControl ? std::max(0.0f, ctlW - actW - gap) : 0.0f) - badgesW - infoW - pinW);
    const bool nameClipped = w::DrawTextFit(dl, bf, ImVec2(o.x, ly + std::floor((nameH - namePx) * 0.5f)), nameColor, row.name.c_str(), nameMaxW);
    float bx = o.x + std::min(w::TextW(bf, row.name.c_str()), nameMaxW);
    if (hasInfo) {
        // Info mark: a small ring with an i; hovering it shows the description.
        const ImVec2 ic(std::round(bx + w::Px(8) + w::Px(8)), std::round(ly + nameH * 0.5f));
        const bool hovInfo = ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(ImVec2(ic.x - w::Px(9), ic.y - w::Px(9)), ImVec2(ic.x + w::Px(9), ic.y + w::Px(9)));
        const ImVec4 ink = hovInfo ? th::Text() : w::Alpha(th::TextMuted(), available ? 0.8f : 0.5f);
        dl->AddCircle(ic, w::Px(7), w::Col(ink), 20, 1.0f);
        w::DrawIcon(dl, w::Icon::Info, ImVec2(ic.x, ic.y + w::Px(1)), w::Col(ink), w::Px(12));
        if (hovInfo) w::Tooltip(row.description.c_str());
        bx += infoW;
    }
    for (const auto& b : badges) {
        bx += w::GapSm();
        bx += w::BadgeAt(dl, ImVec2(bx, ly), b.first, available ? b.second : w::Alpha(b.second, 0.6f));
    }
    bool pinHovered = false;
    if (canPin) {
        const bool pinned = settings_.isPinned(row.id);
        ImGui::SetCursorScreenPos(ImVec2(std::round(bx + w::Px(4)), std::round(ly + (nameH - pinBox) * 0.5f)));
        if (w::IconToggle("##pin", w::Icon::Pin, w::Icon::PinFilled, pinned,
                          pinned ? "Pinned. Click to take it off the top of this page." : "Pin this cheat to the top of this page.", pinBox, pinned || hovRow))
            pinFlip_ = row.id;
        pinHovered = ImGui::IsItemHovered();
    }
    float dy = ly + nameH;
    if (!detail.empty()) {
        DrawWrapped(dl, sf, ImVec2(o.x, dy + w::Px(2)), mutedColor, detail, labelW);
        dy += detailH;
    }
    if (!errorText.empty()) {
        DrawWrapped(dl, sf, ImVec2(o.x, dy + w::Px(2)), th::Bad(), errorText, labelW);
        dy += errH;
    }
    if (!promptText.empty()) DrawWrapped(dl, sf, ImVec2(o.x, dy + w::Px(2)), th::Accent(), promptText, labelW);

    // Control.
    ImGui::BeginDisabled(!available);
    const float ch = w::ControlH();
    switch (row.control) {
    case Control::Toggle: {
        ImGui::SetCursorScreenPos(ImVec2(xCtl + ctlW - w::OnOffW(), cy));
        if (w::OnOff("##toggle", (cs && cs->on) || armed)) request(row, PendingKind::Toggle);
        break;
    }
    case Control::Button: {
        const char* label = "Apply";
        const float bw = actW;
        ImGui::SetCursorScreenPos(ImVec2(xCtl + ctlW - bw, cy));
        if (w::Button(label, w::ButtonKind::Soft, ImVec2(bw, 0))) request(row, PendingKind::Press);
        break;
    }
    case Control::Number: {
        if (!ui.inputInit && cs && cs->controlValue) {
            const std::string t = formatNumber(*cs->controlValue, row.decimals);
            std::snprintf(ui.input, sizeof(ui.input), "%s", t.c_str());
            ui.inputInit = true;
        }
        const char* label = armed ? "Cancel" : "Apply";
        const float bw = actW;
        const float inW = ctlW - bw - w::GapSm();
        ImFont* mf = th::F().mono;
        const float mpx = w::FontPx(mf);
        ImGui::SetCursorScreenPos(ImVec2(xCtl, cy));
        ImGui::PushFont(mf);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(w::Px(12), std::max(0.0f, (ch - mpx) * 0.5f)));
        const ImGuiID inputId = ImGui::GetID("##number");
        const bool active = ImGui::GetActiveID() == inputId;
        if (!active) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0, 0, 0, 0));
        ImGui::SetNextItemWidth(inW);
        const bool enter = ImGui::InputText("##number", ui.input, sizeof(ui.input),
                                            ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
        if (!active) ImGui::PopStyleColor();
        const bool deactivatedEdit = ImGui::IsItemDeactivatedAfterEdit();
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopStyleVar();
        ImGui::PopFont();
        const ImVec2 a(xCtl, cy), b(xCtl + inW, cy + ch);
        const float fr = ImGui::GetStyle().FrameRounding;
        w::InsetEdges(dl, a, b, fr);
        if (active) {
            dl->AddRect(a, b, w::Col(th::Accent()), fr);
        } else {
            // Right-aligned like every number in the kit (ImGui edits left-aligned).
            const bool empty = ui.input[0] == '\0';
            const char* shown = empty ? "New value" : ui.input;
            ImFont* f = empty ? bf : mf;
            const float fpx = w::FontPx(f);
            const float tw = w::TextW(f, shown);
            const float tx = std::max(a.x + w::Px(12), b.x - w::Px(12) - tw);
            dl->PushClipRect(ImVec2(a.x + 1, a.y), ImVec2(b.x - 1, b.y), true);
            dl->AddText(f, fpx, ImVec2(tx, std::floor(a.y + (ch - fpx) * 0.5f)), w::Col(empty ? th::TextDim() : th::Text()), shown);
            dl->PopClipRect();
            if (hovered && available)
                w::Tooltip(("From " + formatControlValue(row, row.min) + " to " + formatControlValue(row, row.max) +
                            ". Enter or Apply writes it; the hotkey applies the last value. Accepts 12,000, 1.5K, 2M.")
                               .c_str());
        }
        if (enter && ui.input[0]) request(row, PendingKind::Number, 0, 0, ui.input);
        else if (deactivatedEdit && ui.input[0]) {
            double v = 0;
            if (parseNumberText(ui.input, v) && v >= row.min && v <= row.max) engine_->setControlValue(row.id, v);
        }
        ImGui::SetCursorScreenPos(ImVec2(xCtl + inW + w::GapSm(), cy));
        if (w::Button(label, w::ButtonKind::Soft, ImVec2(bw, 0))) {
            if (armed) {
                engine_->arm(row.id, false);
                poll(true);
            } else if (ui.input[0]) request(row, PendingKind::Number, 0, 0, ui.input);
            else setRowError(row.cheatIndex, "Type a value first");
        }
        break;
    }
    case Control::Slider: {
        if (!ui.sliderInit) {
            if (cs && cs->controlValue) {
                ui.slider = *cs->controlValue;
                ui.sliderInit = true;
            } else if (!row.factor) {
                const ValueState* vs = valueState(row.valueName);
                if (vs && vs->ok) {
                    ui.slider = std::clamp(vs->value.toDouble(), row.min, row.max);
                    ui.sliderInit = true;
                } else {
                    ui.slider = row.defaultControl;
                }
            } else {
                ui.slider = row.defaultControl;
                ui.sliderInit = true;
            }
        }
        ImFont* mf = th::F().mono;
        const float textW = std::clamp(std::max(w::TextW(mf, formatControlValue(row, row.min).c_str()), w::TextW(mf, formatControlValue(row, row.max).c_str())),
                                       w::Px(40), w::Px(100));
        const char* label = "Apply";
        const float bw = row.factor ? actW : 0.0f;
        // Value box (inset, right-aligned figure), then the bar.
        const float boxW = std::round(textW + w::Px(24));
        const float trackW = ctlW - boxW - w::GapSm() - (row.factor ? bw + w::GapSm() : 0.0f);
        const std::string vt = (ui.sliderInit || available) ? formatControlValue(row, ui.slider) : std::string("--");
        const float mpx = w::FontPx(mf);
        w::InsetField(dl, ImVec2(xCtl, cy), ImVec2(xCtl + boxW, cy + ch), ImGui::GetStyle().FrameRounding);
        dl->AddText(mf, mpx, ImVec2(std::round(xCtl + boxW - w::Px(12) - w::TextW(mf, vt.c_str())), std::floor(cy + (ch - mpx) * 0.5f)),
                    w::Col(available ? th::Text() : th::TextDim()), vt.c_str());
        ImGui::SetCursorScreenPos(ImVec2(xCtl + boxW + w::GapSm(), cy));
        bool released = false;
        w::SliderBar("##slider", &ui.slider, row.min, row.max, row.step, trackW, &released);
        if (ImGui::IsItemActive()) ui.sliderInit = true;
        if (released) {
            if (row.factor) engine_->setControlValue(row.id, ui.slider);
            else request(row, PendingKind::Number, 0, ui.slider);
        }
        if (row.factor) {
            ImGui::SetCursorScreenPos(ImVec2(xCtl + ctlW - bw, cy));
            if (w::Button(label, w::ButtonKind::Soft, ImVec2(bw, 0))) request(row, PendingKind::Number, 0, ui.slider);
        }
        break;
    }
    case Control::Select: {
        const int sel = cs ? cs->selected : -1;
        const bool has = sel >= 0 && static_cast<size_t>(sel) < row.optionNames.size();
        ImGui::SetCursorScreenPos(ImVec2(xCtl, cy));
        ImGui::SetNextItemWidth(ctlW);
        // A long list gets a box to type in, above a list that scrolls by itself.
        const bool longList = row.optionNames.size() > 12;
        if (longList) ImGui::SetNextWindowSizeConstraints(ImVec2(std::max(ctlW, w::Px(320)), 0.0f), ImVec2(FLT_MAX, w::Px(400)));
        if (w::BeginCombo("##select", has ? row.optionNames[static_cast<size_t>(sel)].c_str() : "Choose", !has)) {
            static char find[64] = "";   // one list is open at a time
            bool any = false, picked = false;
            if (longList) {
                if (ImGui::IsWindowAppearing()) {
                    find[0] = 0;
                    ImGui::SetKeyboardFocusHere();
                }
                ImGui::SetNextItemWidth(-FLT_MIN);
                ImGui::InputTextWithHint("##find", "Type to search", find, sizeof(find));
                w::InsetItem();
                ImGui::Dummy(ImVec2(0, w::Px(4)));
                ImGui::BeginChild("##options", ImVec2(0, w::Px(28) * 11));
            }
            for (size_t i = 0; i < row.optionNames.size(); ++i) {
                if (longList && find[0] && !containsText(row.optionNames[i], find)) continue;
                any = true;
                ImGui::PushID(static_cast<int>(i));
                if (w::ComboItem(row.optionNames[i].c_str(), static_cast<int>(i) == sel)) {
                    request(row, PendingKind::Select, static_cast<int>(i));
                    picked = true;
                }
                ImGui::PopID();
            }
            if (longList) {
                if (!any) ImGui::TextDisabled("Nothing found");
                ImGui::EndChild();
                if (picked) ImGui::CloseCurrentPopup();
            }
            w::EndCombo();
        }
        break;
    }
    }
    ImGui::EndDisabled();

    // Live value.
    bool ok = false;
    const std::string live = liveText(row, cs, &ok);
    {
        const bool word = (ok && (row.action == Action::Patch || live == "Active" || armed)) || (row.control == Control::Select && ok && !live.empty() && !std::isdigit(static_cast<unsigned char>(live[0])) && live[0] != '-');
        ImFont* f = word ? bf : th::F().mono;
        if (!word && w::TextW(f, live.c_str()) > valW) f = th::F().monoSmall;
        const float fpx = w::FontPx(f);
        bool clipped = false;
        const std::string t = w::EndEllipsis(f, live.c_str(), valW, &clipped);
        const float tx = xVal + valW - w::TextW(f, t.c_str());
        const ImVec4 color = !ok ? th::TextDim() : (row.action == Action::Patch ? (cs && cs->on ? th::Accent() : th::TextMuted()) : th::Text());
        dl->AddText(f, fpx, ImVec2(std::round(tx), std::floor(cy + (ch - fpx) * 0.5f)), w::Col(color), t.c_str());
        if ((!live.empty() || !row.valueName.empty()) && ImGui::IsMouseHoveringRect(ImVec2(xVal, cy), ImVec2(xVal + valW, cy + ch)) && ImGui::IsWindowHovered()) {
            std::string tip;
            if (armed) {
                tip = status_.state == EngineState::Attached ? "Set up. It starts as soon as the game is ready for it, for example when a save is open."
                                                             : "Set up. It starts with the game.";
            } else if (chrome_.plain) {
                if (!ok) tip = "Nothing to show yet.";
                else if (row.action == Action::Patch) tip = cs && cs->on ? "This cheat is on." : "This cheat is off.";
                else tip = "The value in the game right now.";
            } else if (row.action == Action::Patch) {
                tip = "Code patch. " + std::string(ok ? (cs && cs->on ? "The game's code is patched." : "The game's code is original.") : "Not attached.");
            } else if (!row.valueName.empty()) {
                const ValueState* vs = valueState(row.valueName);
                tip = "Value " + row.valueName + (row.valueType ? std::string(" (") + typeName(*row.valueType) + ")" : std::string()) + ": " +
                      (vs && vs->ok ? live : (vs && !vs->error.empty() ? vs->error : std::string("not read yet")));
                if (vs && vs->ok && word) tip += " (" + vs->text + ")";
                tip += "\nRead from the game 4 times a second.";
            } else {
                tip = "This cheat has no value to show.";
            }
            w::Tooltip(tip.c_str());
        }
    }

    // Hotkey chip.
    const float chipH = w::Px(30);
    drawHotkeyChip(row, cs, ImVec2(xKey, o.y + std::round((rowH - chipH) * 0.5f)), keyW, chipH);

    // Why a cheat is unavailable, anywhere on the row but the chip.
    if (pinHovered) {
        // the pin says what it does
    } else if (!available && ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(rowMin, ImVec2(xKey - gap * 0.5f, rowMax.y))) {
        const std::string reason = cs && !cs->reason.empty() ? cs->reason : std::string("not available");
        // Plain words for most people; the engine's own reason (value, signature, error) otherwise.
        const bool versionMiss = reason.find("signature") != std::string::npos || reason.find("pattern") != std::string::npos;
        if (row.control == Control::Button && (status_.state == EngineState::Waiting || status_.state == EngineState::Detached))
            w::Tooltip("This one acts at once, so it works when the game is running.");
        else if (cs && cs->waiting) w::Tooltip((reason + (reason.empty() || reason.back() == '.' ? "" : ".")).c_str());
        else if (chrome_.plain && versionMiss) w::Tooltip("This cheat does not match your game version, so it is turned off.");
        else w::Tooltip(("Unavailable: " + reason + ".").c_str());
    } else if (available && nameClipped && ImGui::IsMouseHoveringRect(o, ImVec2(o.x + nameMaxW, o.y + rowH)) && ImGui::IsWindowHovered()) {
        w::Tooltip(row.name.c_str());
    }
    ImGui::PopID();
    ImGui::SetCursorScreenPos(ImVec2(o.x, o.y + rowH));
}

void TrainerWindow::drawHotkeyChip(const RowModel& row, const CheatState* cs, ImVec2 pos, float width, float height)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool capturingThis = captureIndex_ == static_cast<int>(row.cheatIndex);
    const std::string key = cs ? cs->hotkey : row.fileHotkey;
    const std::string status = cs ? cs->hotkeyStatus : std::string();
    const bool invalid = status.rfind("invalid", 0) == 0;
    const bool hook = status == "keyboard hook";

    ImGui::SetCursorScreenPos(pos);
    ImGui::InvisibleButton("##hotkey", ImVec2(width, height));
    const bool hov = ImGui::IsItemHovered();
    if (ImGui::IsItemClicked()) {
        if (capturingThis) cancelCapture();
        else beginCapture(static_cast<int>(row.cheatIndex));
    }
    if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

    const ImVec2 a = pos, b(pos.x + width, pos.y + height);
    // A key that is set is a solid key cap; an empty slot is only an outline until the pointer is on it.
    const bool unset = key.empty() && !capturingThis;
    ImVec4 border = w::Alpha(ImVec4(1, 1, 1, 1), unset ? 0.06f : 0.10f);
    ImVec4 bg = w::Alpha(th::Surface2(), unset ? 0.0f : 0.85f);
    if (capturingThis) {
        border = th::Accent();
        bg = w::Alpha(th::Accent(), 0.10f);
    } else if (invalid) {
        border = w::Alpha(th::Bad(), 0.7f);
    } else if (hov) {
        border = w::Alpha(ImVec4(1, 1, 1, 1), 0.18f);
        bg = w::Alpha(th::Surface2(), 0.95f);
    }
    // A key cap: flat, with squarer corners than a button so it reads as a key.
    dl->AddRectFilled(a, b, w::Col(bg), w::RadiusSm());
    dl->AddRect(a, b, w::Col(border), w::RadiusSm(), 0, capturingThis ? std::max(1.0f, w::Px(1.5f)) : 1.0f);

    std::string text;
    ImFont* f = th::F().monoSmall;
    ImVec4 color = th::TextMuted();
    if (capturingThis) {
        text = "Press keys";
        f = th::F().smallText;
        color = th::Accent();
    } else if (key.empty()) {
        text = "Set key";
        f = th::F().smallText;
        color = hov ? th::TextMuted() : th::TextDim();
    } else {
        text = key;
        color = invalid ? th::Bad() : th::Text();
    }
    const float px = w::FontPx(f);
    const float inner = width - w::Px(8) * 2.0f - (hook ? w::Px(8) : 0.0f);
    bool clipped = false;
    const std::string t = w::EndEllipsis(f, text.c_str(), inner, &clipped);
    const float tw = w::TextW(f, t.c_str());
    const float cx = a.x + (width - (hook ? w::Px(8) : 0.0f) - tw) * 0.5f;
    dl->AddText(f, px, ImVec2(std::round(cx), std::floor(a.y + (height - px) * 0.5f)), w::Col(color), t.c_str());
    if (hook && !capturingThis) w::StatusDot(dl, ImVec2(b.x - w::Px(10), a.y + height * 0.5f), th::Warn(), 3.0f);

    if (hov && !capturingThis) {
        std::string tip;
        if (key.empty()) {
            tip = "No hotkey. Click, then press the keys you want.";
        } else {
            tip = "Hotkey " + key + ". ";
            if (status == "registered") tip += "Works everywhere, also while the game has focus.";
            else if (hook) tip += "Another program already registered this key, so Paradox listens with a keyboard hook. It works, but the other program also reacts to it.";
            else if (invalid) tip += "Not usable: " + status.substr(std::min<size_t>(status.size(), 9)) + ".";
            else if (!opt_.hotkeys) tip += chrome_.plain ? "Global hotkeys are turned off." : "Global hotkeys are turned off (--no-hotkeys).";
            else tip += "Not active right now.";
            tip += "\nClick to change it. Esc cancels, Backspace removes the key.";
        }
        if (key != row.fileHotkey) tip += "\nThe cheat file's key is " + (row.fileHotkey.empty() ? std::string("none") : row.fileHotkey) + "; yours is saved for this game.";
        w::Tooltip(tip.c_str());
    }
}

// ---------------------------------------------------------------- side cards
void TrainerWindow::drawSideCards(float width)
{
    const CheatFile& cf = engine_->file();
    const float x0 = ImGui::GetCursorPosX();
    ImFont* sf = th::F().smallText;
    const float spx = SmallPx();

    int rows = 0;   // fact rows drawn in the current card: a hairline goes above every one but the first
    auto kv = [&](const char* key, const std::string& value, const std::string& tip = {}) {
        w::InfoRow(key, value.c_str(), tip.c_str(), rows++ > 0);
    };
    auto caption = [&](const std::string& text, ImVec4 color) {
        const float iw = ImGui::GetContentRegionAvail().x;
        const float h = WrappedH(sf, text, iw);
        DrawWrapped(ImGui::GetWindowDrawList(), sf, ImGui::GetCursorScreenPos(), color, text, iw);
        ImGui::Dummy(ImVec2(iw, h));
    };

    // About this trainer. What the header's tiles already say (multiplayer) is not repeated.
    ImGui::SetCursorPosX(x0);
    if (w::BeginCard("##about", ImVec2(width, 0))) {
        w::CardHeader("About this trainer", nullptr);
        kv("Version", cf.trainer.version.empty() ? "-" : cf.trainer.version);
        if (!cf.trainer.updated.empty()) kv("Updated", w::ShortDate(cf.trainer.updated));
        kv("Author", cf.trainer.author.empty() ? "-" : cf.trainer.author);
        kv("Cheats", std::to_string(menu_.cheatCount) + " in " + std::to_string(menu_.cards.size()) + (menu_.cards.size() == 1 ? " category" : " categories"));
        std::string builds;
        for (const GameBuild& b : cf.game.builds) builds += (builds.empty() ? "" : ", ") + (b.label.empty() ? std::string("unnamed build") : b.label);
        kv("Game version", builds.empty() ? "Any" : builds, builds.empty() ? "The trainer names no game version; it checks every cheat when the game runs." : ("Tested on: " + builds + "."));
        if (!cf.trainer.plugin.empty() && !chrome_.plain) kv("Plugin", cf.trainer.plugin);
    }
    w::EndCard();
    ImGui::Dummy(ImVec2(0, w::Gap()));
    if (chrome_.drawSideCard) {
        ImGui::SetCursorPosX(x0);
        chrome_.drawSideCard(width);
        ImGui::Dummy(ImVec2(0, w::Gap()));
    }

    // Hotkeys: the keys that are set, in the menu's order, as a quick reference.
    rows = 0;
    struct KeyLine {
        const RowModel* row;
        const CheatState* cs;
    };
    std::vector<KeyLine> keys;
    int registered = 0, hooked = 0, invalid = 0, custom = 0;
    for (const CardModel& card : menu_.cards)
        for (const RowModel& r : card.rows) {
            const CheatState* c = cheatState(r.cheatIndex);
            if (!c || c->hotkey.empty()) continue;
            keys.push_back({&r, c});
            if (c->hotkeyStatus == "registered") ++registered;
            else if (c->hotkeyStatus == "keyboard hook") ++hooked;
            else if (c->hotkeyStatus.rfind("invalid", 0) == 0) ++invalid;
        }
    for (const Cheat& c : cf.cheats)
        if (settings_.hotkeys.count(c.id)) ++custom;
    ImGui::SetCursorPosX(x0);
    if (w::BeginCard("##hotkeys", ImVec2(width, 0))) {
        const std::string hint = std::to_string(keys.size()) + (keys.size() == 1 ? " key" : " keys");
        w::CardHeader("Hotkeys", keys.empty() ? nullptr : hint.c_str());
        if (keys.empty()) {
            caption("No hotkeys yet. Click Set key on a cheat's row, then press the keys you want.", th::TextMuted());
        } else {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            ImFont* kf = th::F().monoSmall;
            const float kpx = w::FontPx(kf);
            const float iw = ImGui::GetContentRegionAvail().x;
            const float rowH = w::Px(32), capH = w::Px(22);
            for (const KeyLine& k : keys) {
                const ImVec2 o = ImGui::GetCursorScreenPos();
                ImGui::Dummy(ImVec2(iw, rowH));
                if (rows++ > 0) w::FadeLine(dl, o.x, o.x + iw, o.y + 0.5f, w::Col(th::RowLine()));
                const bool bad = k.cs->hotkeyStatus.rfind("invalid", 0) == 0;
                const float capW = std::max(w::Px(36), std::round(w::TextW(kf, k.cs->hotkey.c_str()) + w::Px(16)));
                const ImVec2 ca(std::round(o.x + iw - capW), std::round(o.y + (rowH - capH) * 0.5f)), cb(ca.x + capW, ca.y + capH);
                dl->AddRectFilled(ca, cb, w::Col(w::Alpha(th::Surface2(), 0.85f)), w::RadiusSm());
                dl->AddRect(ca, cb, w::Col(bad ? w::Alpha(th::Bad(), 0.7f) : w::Alpha(ImVec4(1, 1, 1, 1), 0.10f)), w::RadiusSm());
                dl->AddText(kf, kpx, ImVec2(std::round(ca.x + (capW - w::TextW(kf, k.cs->hotkey.c_str())) * 0.5f), std::floor(ca.y + (capH - kpx) * 0.5f)),
                            w::Col(bad ? th::Bad() : th::Text()), k.cs->hotkey.c_str());
                const bool on = k.cs->on && k.cs->available;
                const bool cut = w::DrawTextFit(dl, sf, ImVec2(o.x, std::floor(o.y + (rowH - spx) * 0.5f)), on ? th::Accent() : (k.cs->available ? th::Text() : th::TextDim()),
                                                k.row->name.c_str(), iw - capW - w::Px(12));
                if (cut && ImGui::IsItemHovered()) w::Tooltip(k.row->name.c_str());
            }
        }
        if (!opt_.hotkeys)
            kv("Global hotkeys", "Off", chrome_.plain ? "Hotkeys are turned off: the keys are shown but do nothing." :
                                                        "Paradox was started with --no-hotkeys (the screenshot harness always is): keys are shown but not registered.");
        else if (hooked && !chrome_.plain) kv("Global hotkeys", std::to_string(registered) + " registered, " + std::to_string(hooked) + " hooked");
        if (custom) kv("Changed by you", std::to_string(custom) + (custom == 1 ? " key" : " keys"), "Your own keys are saved for this game.");
        if (!keys.empty()) {
            ImGui::Dummy(ImVec2(0, w::Px(8)));
            caption("To change a key, click it on the cheat's row.", th::TextDim());
        }
        if (hooked) {
            ImGui::Dummy(ImVec2(0, w::Px(8)));
            caption(std::to_string(hooked) + (hooked == 1 ? " key is" : " keys are") + " also used by another program, which reacts to " + (hooked == 1 ? "it" : "them") + " too.", th::Warn());
        }
        if (invalid) {
            ImGui::Dummy(ImVec2(0, w::Px(8)));
            caption(std::to_string(invalid) + (invalid == 1 ? " key is" : " keys are") + " not valid; hover the key for details.", th::Bad());
        }
    }
    w::EndCard();

    // Cheat file: for people who write cheat files (a file opened on its own, or developer mode).
    if (chrome_.plain) return;
    ImGui::Dummy(ImVec2(0, w::Gap()));
    rows = 0;
    ImGui::SetCursorPosX(x0);
    if (w::BeginCard("##file", ImVec2(width, 0))) {
        w::CardHeader("Cheat file", u8(file_.filename()).c_str());
        kv("Folder", u8(file_.parent_path().filename()), "The cheat file's folder. Open cheat file, at the top, picks another file.");
        if (!cf.game.id.empty()) kv("Game id", cf.game.id);
        kv("Signatures", cf.signatures.empty() ? "-" : cf.signatures);
        kv("Values", std::to_string(cf.values.size()));
        ImGui::Dummy(ImVec2(0, w::Px(8)));
        const float iw = ImGui::GetContentRegionAvail().x;
        const float bw = std::floor((iw - w::GapSm()) * 0.5f);
        if (w::Button("Reload", w::ButtonKind::Secondary, ImVec2(bw, 0))) {
            const std::filesystem::path f = file_;
            open(f);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) w::Tooltip("Read the cheat file again (after editing it). Cheats that are on are turned off first.");
        ImGui::SameLine(0.0f, w::GapSm());
        if (w::Button("Open other", w::ButtonKind::Secondary, ImVec2(iw - bw - w::GapSm(), 0))) openRequested_ = true;
    }
    w::EndCard();
}

// ---------------------------------------------------------------- footer
TrainerWindow::StatusLine TrainerWindow::statusLine() const
{
    StatusLine line;
    line.dot = th::TextDim();
    if (!engine_) {
        line.detail = "No cheat file open";
        return line;
    }
    // The game and what Paradox is doing with it; the full message and the last log line are in
    // the tooltip.
    const CheatFile& cf = engine_->file();
    line.name = cf.game.name.empty() ? u8(file_.filename()) : cf.game.name;
    switch (status_.state) {
    case EngineState::Attached:
        line.dot = status_.cheatsBlocked ? th::Bad() : th::Good();
        line.detail = status_.cheatsBlocked ? "Online, cheats off" : "Attached";
        break;
    case EngineState::Waiting:
        line.dot = th::Warn();
        line.detail = "Waiting for the game";
        break;
    case EngineState::Refused:
        line.dot = th::Bad();
        line.detail = "Refused";
        break;
    case EngineState::BadFile:
        line.dot = th::Bad();
        line.detail = "Cheat file has errors";
        break;
    case EngineState::Detached: line.detail = "Detached"; break;
    case EngineState::Stopped: line.detail = "Stopped"; break;
    }
    line.tip = status_.message;
    if (!status_.log.empty() && !status_.log.back().empty()) line.tip += (line.tip.empty() ? "" : "\n") + status_.log.back();
    return line;
}

void TrainerWindow::drawFooter(float width, float height)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 o = ImGui::GetCursorScreenPos();
    w::FooterBar(dl, o, ImVec2(o.x + width, o.y + height));
    ImFont* sf = th::F().smallText;
    const float spx = SmallPx();
    const float vw = w::DrawCredit(dl, sf, spx, ImVec2(o.x + width - w::Px(16), std::floor(o.y + (height - spx) * 0.5f)));
    const float maxW = width - w::Px(16) - vw - w::Px(24);
    const StatusLine line = statusLine();
    bool hov = false;
    w::FooterStatus("##status", o, height, maxW, line.dot, line.name.c_str(), line.detail.c_str(), false, &hov);
    if (hov && !line.tip.empty()) w::Tooltip(line.tip.c_str());
}

// ---------------------------------------------------------------- popups
void TrainerWindow::drawSignaturesPopup()
{
    if (showSignaturesPopup_) {
        ImGui::OpenPopup("##signatures");
        showSignaturesPopup_ = false;
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(std::min(w::Px(520), vp->Size.x - w::Px(48)), 0),
                                        ImVec2(std::min(w::Px(520), vp->Size.x - w::Px(48)), vp->Size.y - w::Px(96)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(w::Px(20), w::Px(16)));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, th::Surface());
    const bool open = ImGui::BeginPopup("##signatures");
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    if (!open) return;
    w::PopupShadow();
    const EngineStatus& st = status_;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(w::GapSm(), 0.0f));
    ImGui::PushFont(th::F().heading);
    ImGui::TextUnformatted("Signatures");
    ImGui::PopFont();
    ImGui::PushStyleColor(ImGuiCol_Text, th::TextMuted());
    const std::string sub = std::to_string(st.signaturesOk) + " of " + std::to_string(st.signaturesTotal) +
                            " found in this game version. Failed ones come first.";
    ImGui::TextUnformatted(sub.c_str());
    ImGui::PopStyleColor();
    ImGui::Dummy(ImVec2(0, w::Px(12)));
    std::vector<const SignatureState*> list;
    for (const SignatureState& s : st.signatures)
        if (!s.ok) list.push_back(&s);
    for (const SignatureState& s : st.signatures)
        if (s.ok) list.push_back(&s);
    ImFont* mf = th::F().mono;
    ImFont* sf = th::F().smallText;
    const float iw = ImGui::GetContentRegionAvail().x;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    bool first = true;
    for (const SignatureState* s : list) {
        std::string detail;
        if (!s->ok && !s->error.empty()) detail = s->error;
        std::string used;
        for (const std::string& u : s->usedBy) used += (used.empty() ? "Used by " : ", ") + u;
        if (!used.empty()) detail += (detail.empty() ? "" : "\n") + used;
        const float textX = w::Px(20);
        const float dh = detail.empty() ? 0.0f : w::Px(2) + WrappedH(sf, detail, iw - textX);
        const float h = w::Px(20) + dh + w::Px(16);
        const ImVec2 o = ImGui::GetCursorScreenPos();
        if (!first) w::FadeLine(dl, o.x, o.x + iw, o.y + 0.5f, w::Col(th::RowLine()));
        first = false;
        const float y = o.y + w::Px(8);
        w::StatusDot(dl, ImVec2(o.x + w::Px(4), y + w::Px(10)), s->ok ? th::Good() : (s->required ? th::Bad() : th::Warn()));
        const float mpx = w::FontPx(mf);
        const float statusW = w::TextW(th::F().smallText, s->status.c_str());
        w::DrawTextFit(dl, mf, ImVec2(o.x + textX, y + std::floor((w::Px(20) - mpx) * 0.5f)), th::Text(), s->name.c_str(), iw - textX - statusW - w::Px(16));
        dl->AddText(sf, SmallPx(), ImVec2(o.x + iw - statusW, y + std::floor((w::Px(20) - SmallPx()) * 0.5f)),
                    w::Col(s->ok ? th::TextMuted() : th::Bad()), s->status.c_str());
        if (!detail.empty()) DrawWrapped(dl, sf, ImVec2(o.x + textX, y + w::Px(22)), th::TextMuted(), detail, iw - textX);
        ImGui::Dummy(ImVec2(iw, h));
    }
    ImGui::PopStyleVar();
    ImGui::EndPopup();
}

// Presets: save the switches that are on under a name, and bring a set back with one click.
std::vector<std::string> TrainerWindow::switchesOn() const
{
    std::vector<std::string> on;
    for (const CheatState& c : status_.cheats) {
        const RowModel* row = menu_.findRow(c.id);
        if (row && row->control == Control::Toggle && isOn(c)) on.push_back(c.id);
    }
    return on;
}

void TrainerWindow::applyPreset(const CheatPreset& preset)
{
    if (!engine_) return;
    std::vector<PresetSwitch> switches;
    for (const CheatState& c : status_.cheats) {
        const RowModel* row = menu_.findRow(c.id);
        if (!row || row->control != Control::Toggle) continue;
        const auto acc = settings_.warningsAccepted.find(c.id);
        switches.push_back({c.id, isOn(c), c.available || c.armable, !row->warning.empty() && (acc == settings_.warningsAccepted.end() || !acc->second)});
    }
    const PresetPlan plan = planPreset(preset, switches);
    int on = 0, off = 0, failed = 0;
    const auto later = [&](const std::string& id) {
        const RowModel* row = menu_.findRow(id);
        const CheatState* cs = row ? cheatState(row->cheatIndex) : nullptr;
        return cs && cs->armable;
    };
    for (const std::string& id : plan.turnOff) ((later(id) ? engine_->arm(id, false) : engine_->toggle(id, false)).ok ? off : failed)++;
    for (const std::string& id : plan.turnOn) ((later(id) ? engine_->arm(id, true) : engine_->toggle(id, true)).ok ? on : failed)++;
    muteSound();
    poll(true);
    std::string note = "Preset " + preset.name + ": ";
    if (on == 0 && off == 0) note += "the switches already match.";
    else {
        if (on) note += std::to_string(on) + (on == 1 ? " switch on" : " switches on");
        if (off) note += (on ? ", " : "") + std::to_string(off) + " off";
        note += ".";
    }
    const size_t skipped = plan.skipped.size() + static_cast<size_t>(failed);
    if (skipped) note += " " + std::to_string(skipped) + (skipped == 1 ? " could not be turned on here." : " could not be turned on here.");
    restoreNote_ = note;
    restoreNoteUntil_ = ImGui::GetTime() + 8.0;
}

void TrainerWindow::drawPresetsPopup()
{
    if (showPresetsPopup_) {
        ImGui::OpenPopup("##presets");
        showPresetsPopup_ = false;
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float pw = std::min(w::Px(460), vp->Size.x - w::Px(48));
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(pw, 0), ImVec2(pw, vp->Size.y - w::Px(96)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(w::Px(20), w::Px(16)));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, th::Surface());
    const bool open = ImGui::BeginPopup("##presets");
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    if (!open) return;
    w::PopupShadow();
    // Presets work on switches that are set up as well, so the game need not run.
    const bool usable = !status_.cheatsBlocked && (status_.state == EngineState::Attached || status_.state == EngineState::Waiting || status_.state == EngineState::Detached);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(w::GapSm(), 0.0f));
    ImGui::PushFont(th::F().heading);
    ImGui::TextUnformatted("Presets");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, w::Px(2)));
    const float iw = ImGui::GetContentRegionAvail().x;
    ImFont* sf = th::F().smallText;
    ImFont* bf = th::F().bodyBold;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    {
        const std::string sub = "A preset is a set of switches. Applying one turns its switches on and every other switch off.";
        const ImVec2 p = ImGui::GetCursorScreenPos();
        DrawWrapped(dl, sf, p, th::TextMuted(), sub, iw);
        ImGui::Dummy(ImVec2(iw, WrappedH(sf, sub, iw) + w::Px(12)));
    }

    // The saved presets.
    std::string apply, remove;
    if (settings_.presets.empty()) {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float h = w::Px(56);
        w::DashedRect(dl, p, ImVec2(p.x + iw, p.y + h), w::Radius(), w::Col(w::Alpha(th::Sky(), 0.28f)), w::Px(5), w::Px(4));
        const char* none = "No presets yet. Turn on the switches you want, then save them below.";
        w::DrawTextFit(dl, sf, ImVec2(p.x + w::Px(16), std::floor(p.y + (h - SmallPx()) * 0.5f)), th::TextMuted(), none, iw - w::Px(32));
        ImGui::Dummy(ImVec2(iw, h));
    }
    for (size_t i = 0; i < settings_.presets.size(); ++i) {
        const CheatPreset& p = settings_.presets[i];
        ImGui::PushID(static_cast<int>(i));
        const ImVec2 o = ImGui::GetCursorScreenPos();
        const float rowH = w::Px(52);
        if (i > 0) w::FadeLine(dl, o.x, o.x + iw, o.y + 0.5f, w::Col(th::RowLine()));
        const float applyW = std::max(w::Px(80), w::ButtonW("Apply")), delW = w::ControlH();
        const float textW = iw - applyW - delW - w::GapSm() * 2 - w::Px(28);
        w::DrawIcon(dl, w::Icon::Bookmark, ImVec2(o.x + w::Px(8), o.y + rowH * 0.5f), w::Col(th::Accent()));
        w::DrawTextFit(dl, bf, ImVec2(o.x + w::Px(28), o.y + w::Px(8)), th::Text(), p.name.c_str(), textW);
        const std::string count = p.on.empty() ? std::string("Every switch off") : std::to_string(p.on.size()) + (p.on.size() == 1 ? " switch" : " switches");
        dl->AddText(sf, SmallPx(), ImVec2(o.x + w::Px(28), o.y + w::Px(28)), w::Col(th::TextMuted()), count.c_str());
        if (!p.on.empty() && ImGui::IsMouseHoveringRect(o, ImVec2(o.x + w::Px(28) + textW, o.y + rowH))) {
            std::string names;
            for (const std::string& id : p.on) {
                const RowModel* row = menu_.findRow(id);
                names += (names.empty() ? "" : "\n") + (row ? row->name : id + " (not in this trainer any more)");
            }
            w::Tooltip(names.c_str());
        }
        ImGui::SetCursorScreenPos(ImVec2(o.x + iw - delW - w::GapSm() - applyW, std::round(o.y + (rowH - w::ControlH()) * 0.5f)));
        ImGui::BeginDisabled(!usable);
        if (w::Button("Apply", w::ButtonKind::Soft, ImVec2(applyW, 0))) apply = p.name;
        ImGui::EndDisabled();
        if (!usable && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_AllowWhenDisabled)) w::Tooltip("Cheats are off for this game right now.");
        ImGui::SetCursorScreenPos(ImVec2(o.x + iw - delW, std::round(o.y + (rowH - w::ControlH()) * 0.5f)));
        if (w::IconButton("##del", w::Icon::Close, "Delete this preset", delW)) remove = p.name;
        ImGui::SetCursorScreenPos(o);
        ImGui::Dummy(ImVec2(iw, rowH));
        ImGui::PopID();
    }

    // Save the switches that are on now.
    ImGui::Dummy(ImVec2(0, w::Px(16)));
    const std::vector<std::string> on = switchesOn();
    const std::string typed = presetName(presetName_);
    const bool replaces = settings_.findPreset(typed) != nullptr;
    const bool full = !replaces && settings_.presets.size() >= kMaxPresets;
    {
        const std::string head = !usable ? std::string("Cheats are off for this game right now")
                                 : (on.empty() ? std::string("Save now: every switch off") : "Save the " + std::to_string(on.size()) + (on.size() == 1 ? " switch that is on now" : " switches that are on now"));
        dl->AddText(sf, SmallPx(), ImGui::GetCursorScreenPos(), w::Col(th::TextMuted()), head.c_str());
        ImGui::Dummy(ImVec2(iw, SmallPx() + w::Px(8)));
    }
    const char* saveLabel = replaces ? "Replace" : "Save";
    const float saveW = std::max(w::Px(96), w::ButtonW("Replace"));
    const ImVec2 ip = ImGui::GetCursorScreenPos();
    ImGui::BeginDisabled(!usable);
    ImGui::SetNextItemWidth(iw - saveW - w::GapSm());
    const bool enter = ImGui::InputTextWithHint("##presetname", "Name, like: Easy start", presetName_, sizeof(presetName_), ImGuiInputTextFlags_EnterReturnsTrue);
    w::InsetItem();
    ImGui::EndDisabled();
    ImGui::SetCursorScreenPos(ImVec2(ip.x + iw - saveW, ip.y));
    const bool canSave = usable && !typed.empty() && !full && !settingsFile_.empty();
    ImGui::BeginDisabled(!canSave);
    const bool save = w::Button(saveLabel, w::ButtonKind::Primary, ImVec2(saveW, 0));
    ImGui::EndDisabled();
    if (full && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_AllowWhenDisabled)) w::Tooltip("The list is full. Delete a preset first.");
    if ((save || enter) && canSave && settings_.savePreset(typed, on)) {
        presetName_[0] = 0;
        saveSettings();
    }
    if (!remove.empty() && settings_.removePreset(remove)) saveSettings();
    if (!apply.empty()) {
        if (const CheatPreset* p = settings_.findPreset(apply)) {
            const CheatPreset copy = *p;
            applyPreset(copy);
            ImGui::CloseCurrentPopup();
        }
    }
    ImGui::PopStyleVar();
    ImGui::EndPopup();
}

void TrainerWindow::drawWarningDialog()
{
    if (openWarning_) {
        ImGui::OpenPopup("##warning");
        openWarning_ = false;
    }
    const RowModel* row = rowByIndex(pending_.row);
    std::string title = row ? "Use " + row->name + "?" : "Continue?";
    if (w::BeginDialog("##warning", title.c_str())) {
        ImGui::Dummy(ImVec2(0, w::Px(8)));
        w::DialogText(row ? row->warning.c_str() : "");
        ImGui::Dummy(ImVec2(0, w::Px(8)));
        w::DialogText("Paradox asks once for this game.");
        ImGui::Dummy(ImVec2(0, w::Px(16)));
        const w::DialogResult r = w::DialogActions("Use it");
        if (r == w::DialogResult::Confirm && row) {
            settings_.warningsAccepted[row->id] = true;
            saveSettings();
            const Pending p = pending_;
            pending_ = Pending{};
            execute(p);
        } else if (r == w::DialogResult::Cancel) {
            pending_ = Pending{};
        }
        w::EndDialog();
    }
}

}  // namespace paradox::app
