// Paradox UI: shell, theme and widget kit. Every page is a plain function drawn inside the main
// window's content area; the shell owns the window, header strip, sidebar navigation, the status
// pill, toasts and dialogs. Implementation: ui.cpp (shell), theme.cpp (fonts/palette/style),
// widgets.cpp (w:: kit). Guide for page authors: docs/UI_KIT.md.
//
// ---------------------------------------------------------------------------------------------
// LAYOUT SYSTEM (all values are logical px; multiply by theme::Scale(), or use the getters below)
//
//   Grid      4 px base. Spacing tokens: 4, 8, 12, 16, 24, 32 (w::tok::kSpace1..kSpace8).
//   Controls  ONE height for every single-line control: buttons, inputs, combos, sliders, search
//             boxes, toggle rows, segmented controls, header chips, the close button = ControlH()
//             (32). Labels next to controls use ImGui::AlignTextToFramePadding() (or a kit helper)
//             so they are vertically centred on the control.
//   Cards     BeginCard/EndCard. Width = full content width unless placed inside BeginColumns.
//             Padding Pad() (16) on all four sides. Gap between cards Gap() (16): w::CardGap().
//             Card title row: CardHeader / BeginCardHeader..EndCardHeader (ControlH tall, right
//             group ends exactly on the card's inner right edge). Space below a title row: 12.
//   Rows      GapSm() (8) between controls on one line and between stacked rows.
//   Radius    Radius() (6) for cards, controls, popups, dialogs; RadiusSm() (4) for badges,
//             key caps, scrollbar grab. Borders are 1 px hairlines in theme::Border().
//   Fonts     body 15 (text, controls), bodyBold 15 (titles of cards, primary buttons),
//             small 13 (hints, captions, badges, table headers), heading 18 (stat values, dialog
//             titles), title 24 (page title), mono 14 (numbers, addresses, values).
//   Icons     Drawn with ImDrawList (w::DrawIcon), 1.5 px stroke at 100%, inside a 16 px box.
//             Never use unicode symbols (arrows, check marks, triangles, bullets, stars, emoji).
//   Numbers   Right-aligned in tables, mono font, formatted with w::Number / Fixed / Signed /
//             Money / Percent (never "-0.00").
// ---------------------------------------------------------------------------------------------
#pragma once
#include <cfloat>
#include <cstdint>
#include <string>
#include "imgui.h"

namespace sc::ui {

struct Page {
    const char* id;        // stable id, persisted as last-open page
    const char* title;     // shown in sidebar and page header
    const char* group;     // sidebar section: "Game", "Multiplayer", "Tools"
    const char* subtitle;  // one line under the page title
    void (*draw)();
    bool (*available)();   // nullptr = always; false greys the nav item out (e.g. not in game)
};
void RegisterPage(const Page& p);   // call during Init (pages register in a fixed order)

void Init();      // after ImGui context exists: theme::Setup + RegisterAllPages()
void Frame();     // draw everything for this frame (main window only when overlay menu visible;
                  // the compact sync status pill + toasts are always drawn)

enum class ToastKind : uint8_t { Info, Success, Warning, Error };
void Toast(ToastKind kind, const char* fmt, ...);

// Implemented by each page file; RegisterAllPages() in ui.cpp calls them in sidebar order.
void RegisterAllPages();

// Product identity (shell, About, dialogs).
inline constexpr const char* kProductName = "Paradox";
inline constexpr const char* kProductVersion = "1.1.0";
inline constexpr const char* kProductByline = "by thefarawaydev";

namespace theme {
struct Fonts {
    ImFont* body = nullptr;      // Segoe UI 15px
    ImFont* bodyBold = nullptr;  // Segoe UI Semibold 15px
    ImFont* small = nullptr;     // Segoe UI 13px
    ImFont* heading = nullptr;   // Segoe UI Semibold 18px
    ImFont* title = nullptr;     // Segoe UI Semibold 24px
    ImFont* mono = nullptr;      // Consolas 14px
};
void Setup(float dpiScale);      // loads fonts from %WINDIR%\Fonts (falls back to ImGui default), applies style
const Fonts& F();
float Scale();
// Palette (ImVec4)
ImVec4 Bg();        // window background
ImVec4 Surface();   // cards/panels
ImVec4 Surface2();  // inputs, table header, raised elements
ImVec4 Border();
ImVec4 Text();
ImVec4 TextMuted();
ImVec4 Accent();    // azure, as in the Paradox app: primary action, focus, active nav item
ImVec4 Good();
ImVec4 Warn();
ImVec4 Bad();
ImVec4 Info();
}

// Widget kit - use these so pages look consistent.
namespace w {

// ---------------------------------------------------------------- tokens
namespace tok {
inline constexpr float kSpace1 = 4.0f, kSpace2 = 8.0f, kSpace3 = 12.0f, kSpace4 = 16.0f, kSpace6 = 24.0f, kSpace8 = 32.0f;
inline constexpr float kControlH = 32.0f;     // every single-line control
inline constexpr float kCardPad = 16.0f;      // card padding, all four sides
inline constexpr float kCardGap = 16.0f;      // between cards / groups
inline constexpr float kRowGap = 8.0f;        // between controls in a row and between stacked rows
inline constexpr float kRadius = 6.0f;
inline constexpr float kRadiusSm = 4.0f;
inline constexpr float kLabelW = 168.0f;      // form label column
inline constexpr float kValueW = 96.0f;       // value field of w::Slider
inline constexpr float kIconBox = 16.0f;      // icon size
inline constexpr float kStroke = 1.5f;        // icon stroke
inline constexpr float kScreenMargin = 16.0f; // status pill / toasts distance to the screen edge
}
float Px(float logical);     // logical px -> screen px (rounded), e.g. w::Px(tok::kSpace6)
float ControlH();            // height of every single-line control (32)
float Pad();                 // card padding (16)
float Gap();                 // gap between cards / sections (16)
float GapSm();               // gap between controls in a row, between stacked rows (8)
float Radius();              // 6
float RadiusSm();            // 4
float LabelW();              // default form label column (168)
float Stroke();              // icon stroke width (1.5)

// ---------------------------------------------------------------- layout
void VSpace(float px);       // after a finished line: the next item starts exactly px below it
void CardGap();              // VSpace(Gap()) - put between consecutive cards
void SameRow();              // ImGui::SameLine with the standard GapSm() spacing
void AlignRight(float width);   // on the current line: next item of 'width' ends on the right content edge
// Right-aligned group of any items on the current line (measured, so no width maths needed):
//   ImGui::SameLine(); w::BeginRightGroup("##tools"); ...items with w::SameRow()...; w::EndRightGroup();
void BeginRightGroup(const char* id);
void EndRightGroup();
float EqualW(int n, float gutter = -1.0f);   // width of each of n equal items filling the available width
float ButtonW(const char* label);            // natural width of a kit button with this label
float ToggleW(const char* label);            // width of w::Toggle(label)
float HelpW();                               // width of the w::Help marker
void Divider();                              // hairline across the content width, GapSm() above/below

// Equal-width columns with uniform gutters (default Gap()), flush with both content edges.
// if (w::BeginColumns("##stats", 4)) { w::NextColumn(); w::Stat(...); w::NextColumn(); ...; w::EndColumns(); }
bool BeginColumns(const char* id, int columns, float gutter = -1.0f);
void NextColumn();
void EndColumns();

// ---------------------------------------------------------------- text / structure
void PageHeader(const char* title, const char* subtitle);
void SectionTitle(const char* text, const char* hint = nullptr);   // inside a card: same as CardHeader
bool BeginCard(const char* id, ImVec2 size = ImVec2(0, 0));         // bordered surface panel; always call EndCard
void EndCard();
void CardHeader(const char* title, const char* hint = nullptr);    // title row, nothing on the right
// Title row with extra items: BeginCardHeader(title, hint); [left items, e.g. w::Badge];
// CardHeaderRight(); [right items joined with w::SameRow()]; EndCardHeader();
void BeginCardHeader(const char* title, const char* hint = nullptr);
void CardHeaderRight();
void EndCardHeader();
void Caption(const char* text);                    // small muted wrapped text (notes under controls)
void Muted(const char* text);                      // body-size muted text on one line
void Stat(const char* label, const char* value, const char* sub = nullptr, ImVec4 subColor = ImVec4(0, 0, 0, 0));
void StatusDot(ImVec4 color, float radius = 4.0f);                    // inline
void Badge(const char* text, ImVec4 color);                           // tinted label, 20px tall, centred on the line
void Help(const char* text);                                          // (?) marker with tooltip
void KeyValue(const char* key, const char* fmt, ...);                 // read-only row: label column + mono value, click copies
void EmptyState(const char* title, const char* body);
void BrandMark(float size = 0.0f);                                    // the Paradox mark, inline (default 20px)

// ---------------------------------------------------------------- icons
enum class Icon : uint8_t { ChevronDown, ChevronUp, ChevronLeft, ChevronRight, Close, Check, Plus, Minus, Search, Info, Alert };
void DrawIcon(ImDrawList* dl, Icon icon, ImVec2 center, ImU32 color, float size = 0.0f);  // size 0 = kIconBox
void IconInline(Icon icon, ImVec4 color);                             // occupies a 16px square on the current line

// ---------------------------------------------------------------- buttons
enum class ButtonKind : uint8_t { Secondary, Primary, Danger, Ghost };
bool Button(const char* label, ButtonKind kind = ButtonKind::Secondary, ImVec2 size = ImVec2(0, 0));
bool PrimaryButton(const char* label, ImVec2 size = ImVec2(0, 0));    // accent filled
bool SecondaryButton(const char* label, ImVec2 size = ImVec2(0, 0));
bool DangerButton(const char* label, const char* confirmText);        // asks for confirmation in a dialog
// Button row: buttons share ControlH and GapSm(); equal = all buttons get EqualW(count) (fill the row),
// otherwise natural widths; alignRight puts the row against the right content edge.
//   w::BeginButtonRow(2); if (w::RowButton("Make friends")) ...; if (w::RowButton("Make enemies")) ...; w::EndButtonRow();
void BeginButtonRow(int count, bool equal = false, bool alignRight = false);
bool RowButton(const char* label, ButtonKind kind = ButtonKind::Secondary);
void EndButtonRow();
// Segmented control (mutually exclusive options, e.g. game speed, sync mode). Returns true on change.
bool Segmented(const char* id, int* current, const char* const labels[], int count, bool equal = true);

// ---------------------------------------------------------------- inputs (all ControlH tall)
bool Toggle(const char* label, bool* v);                              // switch style checkbox
bool SearchBox(const char* id, char* buf, size_t bufSize, const char* hint = "Search");
bool InputMoney(const char* label, double* v);                        // accepts 1.5B / 200M / 12,000
// Numeric field: mono, right-aligned, accepts 1.5K/2M/3B and commas; commits on Enter / focus loss.
// Width = SetNextItemWidth or the available width. Returns true when *v changed.
bool InputNumber(const char* id, double* v, int decimals = 2, double min = -DBL_MAX, double max = DBL_MAX);
bool InputInt(const char* id, int* v, int min = INT32_MIN, int max = INT32_MAX);
// Slider: slim track + knob on the left, editable value field (kValueW) on the right; the value text
// never overlaps the knob. Width = SetNextItemWidth or available width. Returns true on change.
bool Slider(const char* id, float* v, float min, float max, int decimals = 2, bool showSign = false);
bool SliderInt(const char* id, int* v, int min, int max, const char* suffix = nullptr);
// Combo styled like the inputs (same height, padding, drawn chevron). Pair with w::EndCombo().
bool BeginCombo(const char* id, const char* preview, ImGuiComboFlags flags = 0);
void EndCombo();
bool ComboItem(const char* label, bool selected);                     // row inside BeginCombo
bool Combo(const char* id, int* current, const char* const items[], int count);
void ProgressBar(float fraction, const char* text, ImVec4 color = ImVec4(0, 0, 0, 0));   // ControlH tall

// ---------------------------------------------------------------- forms
// Label column of fixed width shared by every row; the value control fills the rest minus an
// optional trailing action column. Rows are ControlH tall, labels vertically centred.
//   w::BeginForm("##unit", w::ButtonW("Apply"));
//   w::FormRow("Strength", "help"); w::Slider("##str", &v, 0, 1);
//   if (w::FormAction()) if (w::PrimaryButton("Apply", ImVec2(w::FormActionW(), 0))) ...
//   w::EndForm();
void BeginForm(const char* id, float actionW = 0.0f, float labelW = 0.0f);
void FormRow(const char* label, const char* help = nullptr);   // next item width = value column
bool FormAction();                                             // moves to the action column (always true)
float FormActionW();
void FormText(const char* label, const char* value, ImVec4 color = ImVec4(0, 0, 0, 0));   // read-only row
void EndForm();

// ---------------------------------------------------------------- tables
enum class Align : uint8_t { Left, Center, Right };
ImGuiTableFlags TableFlags();   // RowBg | BordersInnerH | PadOuterX | SizingStretchProp | NoSavedSettings
// Standard table: cell padding (8, 4), rows ControlH + 8 tall (dense: text height + 8).
// height > 0 makes it scroll (adds ScrollY + header freeze). Call EndTable only if this returned true.
bool BeginTable(const char* id, int columns, ImGuiTableFlags extraFlags = 0, float height = 0.0f, bool dense = false);
// width: 0 = stretch (weight 1), > 0 = fixed screen px (use w::Px), < 0 = stretch with weight -width.
void TableColumn(const char* label, float width = 0.0f, Align align = Align::Left, ImGuiTableColumnFlags flags = 0);
void TableHeaders();            // header row: ellipsis + tooltip, aligned like the column, drawn sort chevron
void TableRow();                // next row with the table's standard height
// Cell content helpers draw into the CURRENT cell (call ImGui::TableNextColumn() first, as usual):
// text uses the column's Align, is vertically centred in the row, ellipsised with a tooltip.
void CellText(const char* text, ImVec4 color = ImVec4(0, 0, 0, 0));
void CellMono(const char* text, ImVec4 color = ImVec4(0, 0, 0, 0));   // same in the mono font (numbers, hex)
bool CellInputNumber(const char* id, double* v, int decimals = 2, double min = -DBL_MAX, double max = DBL_MAX);   // fills the cell
void EndTable();

// ---------------------------------------------------------------- dialogs
// Centred modal with title, body and right-aligned actions. Open with ImGui::OpenPopup(id).
//   if (w::BeginDialog("##reset", "Reset layout?")) { w::DialogText("..."); if (w::DialogActions("Reset") == w::DialogResult::Confirm) ...; w::EndDialog(); }
enum class DialogResult : uint8_t { None, Cancel, Confirm };
bool BeginDialog(const char* id, const char* title, float width = 0.0f);
void DialogText(const char* text);
DialogResult DialogActions(const char* confirmLabel, ButtonKind kind = ButtonKind::Primary, const char* cancelLabel = "Cancel");
void EndDialog();

// ---------------------------------------------------------------- formatting
std::string Money(double v);                                          // "$1.25B", "-$340"
std::string Number(double v, int decimals = 0);                       // "12,400", never "-0"
std::string Fixed(double v, int decimals = 2);                        // "0.76", "-0.71", never "-0.00"
std::string Signed(double v, int decimals = 2);                       // "+0.76", "-0.71", "0.00"
std::string Percent(double v01, int decimals = 0);                    // 0.43 -> "43%"
std::string Hex(uint64_t v);                                          // "0x7FF6A1B2C3D4"
double NormZero(double v, int decimals);                              // 0 when v rounds to zero at 'decimals'
}
}
