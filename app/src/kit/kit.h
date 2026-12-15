// Paradox UI kit for the app: theme (fonts, palette, token-based ImGui style) and the widgets the
// trainer window is built from. Adapted from the Supreme Ruler 2030 trainer's kit
// (supremeruler2030/src/ui: ui.h, theme.cpp, widgets.cpp) without its game, config and logging
// dependencies.
//
// ---------------------------------------------------------------------------------------------
// LAYOUT SYSTEM (all values are logical px; w::Px() converts to screen px at the current scale)
//
//   Grid      4 px base. Spacing tokens: 4, 8, 12, 16, 24, 32 (tok::kSpace1..kSpace8).
//   Controls  ONE height for every single-line control (buttons, inputs, combos, sliders,
//             toggles) = ControlH() (32). Text next to controls is vertically centred on them.
//   Cards     BeginCard/EndCard: a flat surface with a hairline, a lit top edge and a soft shadow
//             below it, radius 10, padding 16.
//             Gap between cards 16. Card title row is 20 tall, 12 below it.
//   Radius    16 for the two shell panels, 10 for cards, 8 for popups, 4 for controls and
//             chips, 3 for key caps.
//   Depth     Near-black navy surfaces, matte: one flat fill each, no gloss. A cover has a
//             short mirror image under it (Reflection). Depth is a surface step, a crisp 1 px
//             hairline, and a soft dark shadow straight below (RaisedShadow under cards and
//             buttons, FloatShadow around popups). No neumorphism: no light twin shadow, no
//             bevels, nothing pressed in.
//   Fades     Edges fade instead of stopping: scrolling pages fade out at the edge they run
//             under (EndScrollChild), dividers fade out at both ends (FadeLine), outlines are
//             brighter at the top than at the bottom (FadeOutline), and the shell panels
//             stand in a soft shadow.
//   Fonts     body 15, bodyBold 15, small 13, heading 18, title 24, mono 14, monoSmall 12.
//   Icons     Drawn with ImDrawList (DrawIcon), never unicode symbols. Text is plain ASCII.
// ---------------------------------------------------------------------------------------------
#pragma once
#include <cfloat>
#include <cstdint>
#include <string>
#include <vector>

#include "imgui.h"

namespace paradox::ui {

namespace theme {
struct Fonts {
    ImFont* body = nullptr;       // Segoe UI 15px
    ImFont* bodyBold = nullptr;   // Segoe UI Semibold 15px
    ImFont* smallText = nullptr;     // Segoe UI 13px
    ImFont* brand = nullptr;      // Segoe UI Bold 16px
    ImFont* heading = nullptr;    // Segoe UI Bold 18px (card titles)
    ImFont* title = nullptr;      // Segoe UI Black 24px (page titles)
    ImFont* mono = nullptr;       // Consolas 14px
    ImFont* monoSmall = nullptr;  // Consolas 12px
    ImFont* display = nullptr;    // Segoe UI Black 40px (placeholder cover initials, startup)
    ImFont* hero = nullptr;       // Segoe UI Black 32px (game page title)
};
// Loads the fonts from %WINDIR%\Fonts at 'scale' (DPI scale, 1 = 96 dpi) and applies the style.
// May be called again when the DPI changes; the renderer must rebuild its font texture after it.
void Setup(float scale);
const Fonts& F();
float Scale();

ImVec4 Bg();        // window background
ImVec4 BgLift();    // its lighter top
ImVec4 BgDeep();    // its deeper bottom
ImVec4 Accent2();   // periwinkle: where the accent gradient ends (primary buttons, the current page)
ImVec4 AccentFill();   // the deeper accent for filled controls; AccentInk goes on it
ImVec4 Violet();    // second light of the backdrop
ImVec4 Aqua();      // third light of the backdrop
ImVec4 Surface();   // cards
ImVec4 Surface2();  // inputs, raised elements
ImVec4 Border();
ImVec4 RowLine();   // hairline between rows inside a card
ImVec4 Text();
ImVec4 TextMuted();
ImVec4 TextDim();
ImVec4 Accent();    // baby blue: primary action, focus, toggles on, selection
ImVec4 AccentHover();
ImVec4 Sky();       // light tint of the accent: highlights, grid glow
ImVec4 AccentPressed();
ImVec4 AccentInk(); // text and marks on the accent (navy)
ImVec4 Inset();     // fill of inset fields
ImVec4 Good();
ImVec4 Warn();
ImVec4 Bad();
ImVec4 Info();
}  // namespace theme

namespace w {

namespace tok {
inline constexpr float kSpace1 = 4.0f, kSpace2 = 8.0f, kSpace3 = 12.0f, kSpace4 = 16.0f, kSpace6 = 24.0f, kSpace8 = 32.0f;
inline constexpr float kControlH = 32.0f;
inline constexpr float kCardPad = 16.0f;
inline constexpr float kCardGap = 16.0f;
inline constexpr float kRowGap = 8.0f;
inline constexpr float kRadius = 4.0f;
inline constexpr float kRadiusSm = 3.0f;
inline constexpr float kRadiusCard = 10.0f;
inline constexpr float kRadiusPopup = 8.0f;
inline constexpr float kRadiusShell = 16.0f;
inline constexpr float kIconBox = 16.0f;
inline constexpr float kStroke = 1.5f;
}  // namespace tok

float Px(float logical);   // logical px -> screen px (rounded)
float ControlH();
float Pad();
float Gap();
float GapSm();
float Radius();
float RadiusSm();
float RadiusCard();
float RadiusShell();
float Stroke();

// ---------------------------------------------------------------- colours / text helpers
ImVec4 Alpha(ImVec4 c, float a);
ImVec4 Mix(ImVec4 a, ImVec4 b, float t);
ImU32 Col(ImVec4 c);                     // applies the style alpha (disabled state)
float FontPx(ImFont* f);
float TextW(ImFont* f, const char* text, const char* end = nullptr);
// Cuts text at the end to fit maxW ("Treasury of the..."); *clipped tells whether it was cut.
std::string EndEllipsis(ImFont* f, const char* text, float maxW, bool* clipped = nullptr);
// "head...tail" (keeps the end of file names).
std::string MiddleEllipsis(ImFont* f, const char* text, float maxW);
// Draws text clipped with an ellipsis into [x, x + maxW]; returns true when it was cut.
bool DrawTextFit(ImDrawList* dl, ImFont* f, ImVec2 pos, ImVec4 color, const char* text, float maxW);
// The app credit for status bars, right-aligned so it ends at rightTop.x:
// "Paradox by thefarawaydev   v0.1.0". Returns its width.
float DrawCredit(ImDrawList* dl, ImFont* f, float px, ImVec2 rightTop);
float CreditW(ImFont* f, float px);
inline constexpr const char* kAppCredit = "Paradox by thefarawaydev";
// Tooltip with wrapped text (ImGui::SetTooltip does not wrap).
void Tooltip(const char* text);
// A fact line in a side card: 32 high, the key muted on the left, the value on the right
// (shortened to fit; the tooltip then has all of it). `line` draws a hairline above the row;
// pass false for the first row of a run.
void InfoRow(const char* key, const char* value, const char* tip = nullptr, bool line = true);
// "2026-12-13" as "13 Dec 2026"; anything else comes back unchanged.
std::string ShortDate(const std::string& iso);

// ---------------------------------------------------------------- depth (neumorphism and glass)
// Soft two-sided shadow of a raised shape: dark down-right, faint light up-left. Draw it BEFORE
// the shape's fill (or, for child windows, on the parent's draw list: children render on top).
// 'depth' scales the offset (1 = cards, 0.5 = buttons and pills).
void RaisedShadow(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius, float depth = 1.0f);
// The shadow around a popup, drawn from inside it (rings outside its edge only).
void FloatShadow(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius);
// FloatShadow for the popup or dialog being drawn; call it right after it opens.
void PopupShadow();
// EndChild for a scrolling page, with a fade over the edge its content runs under.
void EndScrollChild();
// A short mirror image under a picture (a..b, drawn with uv0..uv1), fading out downwards.
void Reflection(ImDrawList* dl, ImTextureID tex, ImVec2 a, ImVec2 b, ImVec2 uv0, ImVec2 uv1, float rounding, float height, float alpha = 0.22f);
// Shadow + surface fill + a faint light edge: a raised panel in one call.
void RaisedPanel(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius, ImVec4 fill, float depth = 1.0f);
// Inner edges of an inset field (dark top-left, faint light bottom-right); draw over its fill.
void InsetEdges(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius);
void InsetField(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius);   // fill + edges
void InsetItem();   // InsetEdges on the last item (an InputText or combo frame)
// Translucent surface with a 1 px light edge. 'corners' are ImDrawFlags_RoundCorners* (0 = all).
void GlassPanel(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius, float alpha = 0.7f, ImDrawFlags corners = 0);
// The lit top edge of a glass panel: a short highlight line inside its top border.
void GlassSheen(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius);
// A strip of glass across the window (top bar): translucent surface, light bottom edge.
void GlassBar(ImDrawList* dl, ImVec2 a, ImVec2 b);
// One cell of a game page's status row: a dot, a label and a value against the right edge.
struct StatusTile {
    std::string id, label, value, tip;
    ImVec4 dot{};
    bool clickable = false;
};
// Equal status tiles across 'width' at 'pos', each as tall as a hero button (40). As many columns
// as fit at 176 px, balanced over the rows (four tiles go 2 + 2, never 3 + 1). The last tile of a
// row ends exactly at pos.x + width. Shows each tile's tip on hover. Returns the height used;
// *clicked is the index of a clickable tile that was clicked, else -1.
float StatusTiles(ImVec2 pos, float width, const std::vector<StatusTile>& tiles, int* clicked = nullptr);
// The bottom bar: the same surface as the title bar, with its hairline on top.
void FooterBar(ImDrawList* dl, ImVec2 a, ImVec2 b);
// The bottom bar's one status item, at the bar's left end: a dot, a name, a short rule and a
// detail in muted text. With 'clickable' it is a segment that lifts under the pointer; returns
// true when clicked. An empty name shows the detail alone.
bool FooterStatus(const char* id, ImVec2 o, float height, float maxW, ImVec4 dot, const char* name, const char* detail, bool clickable, bool* hovered = nullptr);
// The window's backdrop, which the glass panels sit on: the base colour running from light (top)
// to deep (bottom), and slow coloured lights drifting over it. 'strength' scales the lights.
void Backdrop(ImDrawList* dl, ImVec2 a, ImVec2 b, float strength = 1.0f);

// ---- the window's shell: the sidebar and the page are two panels that float on the backdrop,
// with a gap between them and a margin to the window's edge.
struct Shell {
    float margin = 0.0f, gap = 0.0f, radius = 0.0f;
    ImVec2 sideA, sideB;      // the sidebar panel
    ImVec2 mainA, mainB;      // the page panel
    bool wide = false;        // the sidebar shows labels (else icons only)
    float brandH = 0.0f;      // the brand row at the top of the sidebar
    ImVec2 markPos;           // the brand mark in that row ...
    float markSize = 0.0f;
    ImVec2 namePos;           // ... and where "Paradox" starts beside it (wide only)
};
// The shell for a window at `pos` of `size`. `sidebar` false gives one panel (mainA/mainB) and
// puts the brand in its top left.
Shell ShellFor(ImVec2 pos, ImVec2 size, bool sidebar = true);
// A window that draws its own title strip (kit/frame.h) sets the strip's height here, in logical
// pixels; the shell's panels then start below it instead of one margin from the top. 0 is none.
void SetTopStrip(float logical);
float TopStrip();
ImVec4 ShellFill();
// The backdrop behind the panels: the lit backdrop under a navy wash, so the panels stand off it.
void ShellBackdrop(ImDrawList* dl, ImVec2 a, ImVec2 b, const Shell& sh);
// One panel: its fill and hairline.
void ShellPanel(ImDrawList* dl, ImVec2 a, ImVec2 b);
// Call after everything inside a panel is drawn. Whatever is in the panel is clipped to a plain
// rectangle (pages, their art, scrollbars), so this repaints the four corners outside the
// panel's rounding with the backdrop and puts the hairline back on top. It makes a child window
// that takes no input; ShellBackdrop must have been drawn this frame.
void ShellCorners(const char* id, ImVec2 a, ImVec2 b);
// Small lights that run along the lines of a PageGrid drawn with the same cell and glow point.
void GridSparks(ImDrawList* dl, ImVec2 a, ImVec2 b, float cell, ImVec2 glow);
// The clock of the background animation. The app advances it once a frame (not at all when
// animations are off) or pins it (the render harness), so every animated backdrop agrees.
void AdvanceMotion(float dt, bool enabled);
void PinMotion(double seconds);
double MotionTime();
// The page grid: hairlines every 'cell' px (the memory-map look), strongest near 'glow' (a point
// on the page) and fading with distance, with brighter dots where lines cross near it.
void PageGrid(ImDrawList* dl, ImVec2 a, ImVec2 b, float cell, ImVec2 glow);
// A filled (rounded) rectangle whose colour, alpha included, runs from c0 to c1, left to right
// or top to bottom. The anti-aliased edge keeps its softness.
// A hairline that fades out at both ends (y, or x for the vertical one, is the pixel centre).
void FadeLine(ImDrawList* dl, float x0, float x1, float y, ImU32 col);
void FadeLineV(ImDrawList* dl, float x, float y0, float y1, ImU32 col);
// A rounded outline that fades from 'top' at its top edge to 'bottom' at its bottom edge.
void FadeOutline(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius, ImU32 top, ImU32 bottom);
void GradientRect(ImDrawList* dl, ImVec2 a, ImVec2 b, float rounding, ImU32 c0, ImU32 c1, bool vertical = false, ImDrawFlags flags = 0);
// A dashed outline of a rounded rectangle ("put something here"): dashes of 'dash' px, 'gap' apart.
void DashedRect(ImDrawList* dl, ImVec2 a, ImVec2 b, float rounding, ImU32 col, float dash, float gap, float thickness = 1.0f);
// A smooth radial light: 'inner' at the centre fading to 'outer' at 'radius' (vertex colours, no
// rings).
void RadialGlow(ImDrawList* dl, ImVec2 center, float radius, ImU32 inner, ImU32 outer, int segments = 64);
// An inset tile with a fine grid in it (empty states, the splash).
void GridField(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius, float cell);

// ---------------------------------------------------------------- structure
// Glass card (translucent, lit top edge, soft shadow). Always call EndCard.
bool BeginCard(const char* id, ImVec2 size = ImVec2(0, 0));
void EndCard();
// Title row (20 tall) with an optional muted hint after the title, 12 below it.
void CardHeader(const char* title, const char* hint = nullptr);
void StatusDot(ImDrawList* dl, ImVec2 center, ImVec4 color, float radius = 4.0f);
// Tinted label, 20 px tall, drawn at 'pos' (top-left); returns its width.
float BadgeAt(ImDrawList* dl, ImVec2 pos, const char* text, ImVec4 color);
float BadgeW(const char* text);
void BrandMarkAt(ImDrawList* dl, ImVec2 p, float size, float alpha = 1.0f, float drawn = 1.0f);
// A keyboard key: mono label on a raised cap, 24 px tall. Returns its width.
float KeycapW(const char* text);
float KeycapAt(ImDrawList* dl, ImVec2 pos, const char* text);
void EmptyState(const char* title, const char* body);

// ---------------------------------------------------------------- icons
enum class Icon : uint8_t { ChevronDown, ChevronUp, Close, Check, Plus, Info, Alert, Folder, ChevronLeft, ChevronRight, Grid, Download,
                            Gear, Search, Play, Help, Pulse, Send, Bookmark,
                            // marks the user sets: a favourite game, a pinned cheat (outline, and filled when set)
                            Star, StarFilled, Pin, PinFilled,
                            // the trainer categories
                            Person, Coins, Box, Truck, Globe, Sliders };
void DrawIcon(ImDrawList* dl, Icon icon, ImVec2 center, ImU32 color, float size = 0.0f);

// ---------------------------------------------------------------- buttons and inputs
// Soft: accent-tinted glass (the cheat rows' Apply), quieter than Primary.
enum class ButtonKind : uint8_t { Secondary, Primary, Danger, Ghost, Soft };
float ButtonW(const char* label);        // natural width of a kit button (at least ControlH)
bool Button(const char* label, ButtonKind kind = ButtonKind::Secondary, ImVec2 size = ImVec2(0, 0));
// A compact choice (28 high, small text): suggested questions, related topics.
float ChipW(const char* label);
bool Chip(const char* label);
// Button with a leading icon (label drawn after it); width from ButtonIconW.
float ButtonIconW(const char* label);
bool ButtonIcon(const char* id, Icon icon, const char* label, ButtonKind kind = ButtonKind::Secondary, ImVec2 size = ImVec2(0, 0));
// Switch, ControlH tall, 40 px wide track; returns true when clicked (the caller flips the state).
float ToggleW();
bool Toggle(const char* id, bool on);
// Slim track + knob of the given width. Returns true while the value changes; *released is set
// on the frame the drag ends.
bool SliderTrack(const char* id, double* v, double min, double max, double step, float width, bool* released);
// A filled bar (ControlH tall): accent up to the value, a light handle on it. Same contract as
// SliderTrack.
bool SliderBar(const char* id, double* v, double min, double max, double step, float width, bool* released);
// Off | On segmented switch, ControlH tall. Returns true when the side that is not current is
// clicked (the caller flips the state).
float OnOffW();
bool OnOff(const char* id, bool on);
// Round glass button with one icon (size = its diameter, 0 = 36). Tooltip on hover.
bool IconButton(const char* id, Icon icon, const char* tip, float size = 0.0f, bool active = false);
// A mark the user sets or clears (a favourite, a pin): the icon alone, muted, and the accent when
// it is set. 'size' is the square that takes the click (0 = 24). With 'shown' false it draws
// nothing until the keyboard focus is on it, so a row can show it only under the pointer and it
// stays reachable with Tab. 'plate' puts a small dark tile behind it, for use on a picture.
// Returns true when clicked (the caller flips the state).
bool IconToggle(const char* id, Icon off, Icon on, bool set, const char* tip, float size = 0.0f, bool shown = true, bool plate = false);
// Combo styled like the inputs; pair with EndCombo(). Width = SetNextItemWidth.
bool BeginCombo(const char* id, const char* preview, bool previewMuted = false);
void EndCombo();
bool ComboItem(const char* label, bool selected);

// ---------------------------------------------------------------- dialogs
enum class DialogResult : uint8_t { None, Cancel, Confirm };
bool BeginDialog(const char* id, const char* title, float width = 0.0f);
void DialogText(const char* text);
DialogResult DialogActions(const char* confirmLabel, ButtonKind kind = ButtonKind::Primary, const char* cancelLabel = "Cancel");
void EndDialog();

}  // namespace w
}  // namespace paradox::ui
